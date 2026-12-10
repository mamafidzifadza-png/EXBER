// ─────────────────────────────────────────────────────────────────────────────
//  EXBER desktop host — Win32 window + WebView2
//
//  The window is a thin shell: it renders "EXBER — Script Hub UI.html" in a
//  WebView2 control and forwards the page's window.exber calls to the external
//  Roblox client.
//
//  Attach is external only: no DLL, no remote thread, no code inside Roblox.
//  We open the process for memory access and keep a handle for later stages.
//
//    JS  → host : { kind:"req", id, op:"attach"|"detach"|"execute", code? }
//    host → JS  : { kind:"reply", id, ok, pid, error }
//    host → JS  : { kind:"output", level, text }
//    host → JS  : { kind:"status", ready, pid }
// ─────────────────────────────────────────────────────────────────────────────

#include <Windows.h>
#include <dwmapi.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <wrl.h>
#include <WebView2.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "bridge/bridge.hpp"
#include "rbx/memory.hpp"
#include "rbx/datamodel.hpp"
#include "rbx/executor.hpp"
#include "rbx/offsets.hpp"
#include "rbx/process.hpp"

#include "resource.h"

using namespace Microsoft::WRL;

namespace {

constexpr UINT WM_EXBER_OUTPUT = WM_APP + 1;
constexpr UINT WM_EXBER_STATUS = WM_APP + 2;
constexpr UINT WM_EXBER_REPLY  = WM_APP + 3;

constexpr wchar_t kWindowClass[] = L"EXBERHostWindow";
constexpr wchar_t kWindowTitle[] = L"EXBER (SynapseZ Mod) v1.0.8";

struct OutputMsg {
    std::string level;
    std::string text;
};

struct StatusMsg {
    bool  ready;
    DWORD pid;
};

struct ReplyMsg {
    int         id;
    bool        ok;
    DWORD       pid;
    std::string error;
};

HWND                                g_hwnd = nullptr;
ComPtr<ICoreWebView2Environment>    g_env;
ComPtr<ICoreWebView2Controller>     g_controller;
ComPtr<ICoreWebView2>               g_webview;

std::mutex              g_processMtx;
std::unique_ptr<Rbx::Process> g_process;
std::atomic<bool>       g_attached{ false };
std::atomic<bool>       g_attaching{ false };
std::atomic<bool>       g_executing{ false };
std::atomic<DWORD>      g_robloxPid{ 0 };

std::mutex              g_bridgeMtx;
Exber::Bridge::Config   g_bridge;
std::atomic<bool>       g_hasBridge{ false };

std::mutex              g_logMtx;
std::ofstream           g_log;

// ── logging ─────────────────────────────────────────────────────────────────

void LogLine(const std::string& level, const std::string& text) {
    std::lock_guard<std::mutex> lock(g_logMtx);
    if (!g_log.is_open()) return;

    SYSTEMTIME now{};
    GetLocalTime(&now);

    char stamp[32] = {};
    sprintf_s(stamp, "%02u:%02u:%02u.%03u", now.wHour, now.wMinute, now.wSecond,
              now.wMilliseconds);

    g_log << stamp << " [" << level << "] " << text << '\n';
    g_log.flush();
}

void InitLog() {
    wchar_t tempPath[MAX_PATH] = {};
    DWORD   length = GetTempPathW(MAX_PATH, tempPath);
    if (length == 0) return;

    std::filesystem::path path = std::filesystem::path(tempPath) / L"exber-host.log";

    std::error_code ec;
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 2u * 1024u * 1024u)
        std::filesystem::remove(path, ec);

    std::lock_guard<std::mutex> lock(g_logMtx);
    g_log.open(path, std::ios::app);
    if (g_log.is_open()) {
        g_log << "\n=== EXBER host start ===\n";
        g_log.flush();
    }
}

// ── small string helpers ────────────────────────────────────────────────────

std::string JsonEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char c : text) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8] = {};
                    sprintf_s(buf, "\\u%04x",
                              static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

// Reads an integer value for a flat JSON key. The request payload is produced
// by JSON.stringify, so there is no whitespace to worry about beyond spaces.
int ParseIntKey(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\":";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return 0;
    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) pos++;
    return std::atoi(json.c_str() + pos);
}

// Reads a string value for a flat JSON key.
std::string ParseStringKey(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\":\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();

    std::string value;
    bool escaped = false;
    while (pos < json.size()) {
        char c = json[pos++];
        if (escaped) {
            switch (c) {
                case '"':  value += '"';  break;
                case '\\': value += '\\'; break;
                case 'n':  value += '\n'; break;
                case 'r':  value += '\r'; break;
                case 't':  value += '\t'; break;
                default:   value += c;    break;
            }
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == '"') {
            break;
        } else {
            value += c;
        }
    }
    return value;
}

// ── host → page pushes (any thread) ─────────────────────────────────────────

void PostJsonToWeb(const std::string& json) {
    if (!g_webview) return;
    std::wstring wide = Rbx::WideFromUtf8(json);
    g_webview->PostWebMessageAsJson(wide.c_str());
}

void PushOutput(const std::string& level, const std::string& text) {
    LogLine(level, text);
    if (!g_hwnd) return;
    auto* msg = new OutputMsg{ level, text };
    if (!PostMessageW(g_hwnd, WM_EXBER_OUTPUT, 0, reinterpret_cast<LPARAM>(msg)))
        delete msg;
}

void PushStatus(bool ready, DWORD pid) {
    if (!g_hwnd) return;
    auto* msg = new StatusMsg{ ready, pid };
    if (!PostMessageW(g_hwnd, WM_EXBER_STATUS, 0, reinterpret_cast<LPARAM>(msg)))
        delete msg;
}

void Reply(int id, bool ok, DWORD pid, const std::string& error) {
    LogLine(ok ? "reply" : "error",
            std::string(ok ? "ok" : "fail") + " id=" + std::to_string(id) +
            (error.empty() ? "" : " : " + error));
    if (!g_hwnd || id == 0) return;
    auto* msg = new ReplyMsg{ id, ok, pid, error };
    if (!PostMessageW(g_hwnd, WM_EXBER_REPLY, 0, reinterpret_cast<LPARAM>(msg)))
        delete msg;
}

// ── page → host requests ────────────────────────────────────────────────────

void FinishAttach(int reqId, bool ok, DWORD pid, const std::string& error) {
    g_attaching = false;
    if (!ok) g_attached = false;
    Reply(reqId, ok, pid, error);
}

std::string DescribeModule(const Rbx::ModuleInfo& module) {
    return Rbx::Hex(module.base) + " (" + std::to_string(module.size / 1024) + " KiB)";
}

std::filesystem::path HostDirectory() {
    wchar_t path[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) return {};
    return std::filesystem::path(path).parent_path();
}

void StartAttach(int reqId) {
    if (g_attached.load()) {
        Reply(reqId, true, g_robloxPid.load(), "");
        return;
    }
    if (g_attaching.exchange(true)) {
        Reply(reqId, false, 0, "Attach sedang berjalan.");
        return;
    }

    std::thread([reqId]() {
        DWORD pid = Rbx::FindProcessId(L"RobloxPlayerBeta.exe");
        if (pid == 0) {
            FinishAttach(reqId, false, 0,
                         "RobloxPlayerBeta.exe tidak berjalan. Buka Roblox dulu.");
            return;
        }

        PushOutput("info", "Attach: PID " + std::to_string(pid) + ", membuka proses...");

        auto process = std::make_unique<Rbx::Process>();
        if (!process->AttachPid(pid)) {
            FinishAttach(reqId, false, 0,
                         "Gagal membuka proses: " + Rbx::Utf8FromWide(process->LastError()));
            return;
        }

        Rbx::ModuleInfo module = process->MainModule();
        if (module.base == 0 || module.size == 0) {
            FinishAttach(reqId, false, 0,
                         "Tidak bisa membaca daftar module Roblox. Jalankan sebagai Administrator.");
            return;
        }

        Rbx::Memory memory(process->Handle());
        uint16_t    dosMagic = 0;
        if (!memory.Read(module.base, dosMagic)) {
            FinishAttach(reqId, false, 0,
                         "Tidak bisa membaca memori Roblox. Coba jalankan EXBER sebagai Administrator.");
            return;
        }
        if (dosMagic != IMAGE_DOS_SIGNATURE) {
            FinishAttach(reqId, false, 0,
                         "Header module Roblox tidak valid (bukan MZ). Proses mungkin sedang keluar.");
            return;
        }

        std::wstring version = process->Version();
        std::string  versionText = version.empty() ? "versi tidak terbaca" : Rbx::Utf8FromWide(version);

        // Resolve the instance layout and the live DataModel now, so the
        // execution stage can walk CoreGui without re-attaching.
        Rbx::OffsetStore offsetStore;
        offsetStore.Load(HostDirectory() / L"offsets.json");
        Rbx::InstanceLayout layout = Rbx::LoadInstanceLayout(offsetStore, versionText);

        uintptr_t dataModelFromJob = 0x1F0;
        if (auto value = offsetStore.Get(versionText, "DataModelFromJob"))
            dataModelFromJob = static_cast<uintptr_t>(*value);

        Rbx::DataModelLocation dm =
            Rbx::LocateDataModel(memory, layout, dataModelFromJob);
        if (dm.address != 0) {
            Rbx::Instance dataModel(&memory, dm.address, layout);
            std::string line = "DataModel: " + dataModel.Name() + " [" +
                               dataModel.ClassName() + "] via " + dm.source + " @ " +
                               Rbx::Hex(dm.address);
            LogLine("info", line);
            PushOutput("info", line);
        } else {
            LogLine("warn", "DataModel tidak ketemu dari log seed");
            PushOutput("info", "DataModel belum ketemu — join game dulu, lalu attach ulang.");
        }

        {
            std::lock_guard<std::mutex> lock(g_processMtx);
            if (g_process) g_process->Detach();
            g_process = std::move(process);
        }

        // The execution bridge is optional: without bridge.json the host keeps
        // its own external pipeline, with one it just forwards the source text.
        {
            Exber::Bridge::Config bridge;
            const bool loaded = Exber::Bridge::LoadConfig(HostDirectory() / L"bridge.json", bridge);

            std::lock_guard<std::mutex> lock(g_bridgeMtx);
            g_bridge    = bridge;
            g_hasBridge = loaded;
        }

        if (g_hasBridge.load()) {
            std::lock_guard<std::mutex> lock(g_bridgeMtx);
            if (g_bridge.kind == Exber::Bridge::Kind::None) {
                PushOutput("warn", "bridge.json ada tapi type-nya \"none\" — execute dilewati.");
            } else {
                PushOutput("ok", "Bridge aktif: " + Exber::Bridge::Describe(g_bridge));
            }
        } else {
            PushOutput("warn",
                       "bridge.json tidak ditemukan — execute akan pakai pipeline bytecode "
                       "eksternal yang butuh offsets 0.750.");
        }

        g_robloxPid = pid;
        g_attached  = true;
        g_attaching = false;

        Reply(reqId, true, pid, "");
        PushStatus(true, pid);
        PushOutput("ok", "Terhubung ke Roblox PID " + std::to_string(pid) + " — " + versionText +
                         ", base " + DescribeModule(module) + ".");
        PushOutput("info", "Mode external: tidak ada DLL atau thread di dalam Roblox.");
    }).detach();
}

// Runs the shared external pipeline: compile with Luau 749, encode the opcodes,
// write the RSB1 payload into VRNavigation's holder, then let the client reload
// that module through the player list trigger.
void StartExecute(int reqId, const std::string& code) {
    if (!g_attached.load()) {
        Reply(reqId, false, 0, "Belum attach.");
        return;
    }
    if (code.empty()) {
        Reply(reqId, false, 0, "Script kosong.");
        return;
    }
    if (g_executing.exchange(true)) {
        Reply(reqId, false, 0, "Execute sedang berjalan.");
        return;
    }

    const DWORD pid = g_robloxPid.load();

    // Preferred path: hand the source to the engine that already runs inside
    // Roblox. Nothing is written into the client from here.
    Exber::Bridge::Config bridge;
    bool useBridge = false;
    {
        std::lock_guard<std::mutex> lock(g_bridgeMtx);
        if (g_hasBridge.load() && g_bridge.kind != Exber::Bridge::Kind::None) {
            bridge    = g_bridge;
            useBridge = true;
        }
    }

    if (useBridge) {
        PushOutput("info", "Execute: kirim lewat " + Exber::Bridge::Describe(bridge) + "...");
        std::thread([reqId, pid, code, bridge]() {
            struct Release {
                ~Release() { g_executing = false; }
            } release;

            Exber::Bridge::Result result =
                Exber::Bridge::Execute(bridge, code, pid, "exber");
            if (!result.ok) {
                PushOutput("error", "Bridge gagal: " + result.error);
                Reply(reqId, false, pid, result.error);
                return;
            }

            PushOutput("ok", "Execute terkirim — " + result.detail);
            Reply(reqId, true, pid, "");
        }).detach();
        return;
    }

    PushOutput("info", "Execute: compile bytecode Luau 749...");

    std::thread([reqId, pid, code]() {
        struct Release {
            ~Release() { g_executing = false; }
        } release;

        // Held for the whole run so a detach cannot close the handle mid write.
        std::lock_guard<std::mutex> lock(g_processMtx);
        if (!g_process) {
            Reply(reqId, false, 0, "Proses Roblox sudah dilepas.");
            return;
        }

        Rbx::OffsetStore store;
        store.Load(HostDirectory() / L"offsets.json");

        std::wstring version = g_process->Version();
        std::string  versionText = Rbx::Utf8FromWide(version);

        Rbx::Memory memory(g_process->Handle());

        Rbx::ExecConfig config;
        config.pid       = pid;
        config.instances = Rbx::LoadInstanceLayout(store, versionText);
        config.trigger   = true;
        if (auto value = store.Get(versionText, "ModuleScriptEmbedded"))
            config.scripts.embedded = static_cast<uintptr_t>(*value);
        if (auto value = store.Get(versionText, "BytecodeBuffer"))
            config.scripts.data = static_cast<uintptr_t>(*value);
        if (auto value = store.Get(versionText, "BytecodeSize"))
            config.scripts.size = static_cast<uintptr_t>(*value);
        if (auto value = store.Get(versionText, "ModuleScriptThis"))
            config.thisOffset = static_cast<uintptr_t>(*value);

        uintptr_t dataModelFromJob = 0x1F0;
        if (auto value = store.Get(versionText, "DataModelFromJob"))
            dataModelFromJob = static_cast<uintptr_t>(*value);

        // Re-located on every execute: a server hop swaps the DataModel out.
        Rbx::DataModelLocation dm =
            Rbx::LocateDataModel(memory, config.instances, dataModelFromJob);
        if (dm.address == 0) {
            PushOutput("warn", "Execute: DataModel tidak ketemu — masih di halaman home?");
            Reply(reqId, false, pid, "DataModel tidak ketemu. Join game dulu, lalu attach ulang.");
            return;
        }
        config.dataModel = dm.address;

        Rbx::ExecOutcome outcome = Rbx::ExecuteSource(memory, config, code);
        if (!outcome.ok) {
            PushOutput("error", "Execute gagal: " + outcome.error);
            Reply(reqId, false, pid, outcome.error);
            return;
        }

        PushOutput("ok", "Execute ok — bytecode " + std::to_string(outcome.rawSize) + " B (" +
                             std::to_string(outcome.packedSize) + " B packed) di module " +
                             Rbx::Hex(outcome.targets.module));
        PushOutput("info", "Output script ada di console Roblox (F9).");
        Reply(reqId, true, pid, "");
    }).detach();
}

void DoDetach(int reqId) {
    g_attached = false;

    {
        std::lock_guard<std::mutex> lock(g_processMtx);
        if (g_process) g_process->Detach();
    }

    g_robloxPid = 0;
    Reply(reqId, true, 0, "");
    PushStatus(false, 0);
    PushOutput("info", "Detach: handle proses ditutup.");
}

void HandleWebMessage(const std::string& raw) {
    int id = ParseIntKey(raw, "id");
    std::string op = ParseStringKey(raw, "op");

    if (op == "attach") {
        StartAttach(id);
    } else if (op == "detach") {
        DoDetach(id);
    } else if (op == "execute") {
        StartExecute(id, ParseStringKey(raw, "code"));
    } else {
        Reply(id, false, 0, "Operasi tidak dikenal: " + op);
    }
}

// ── bridge shim injected into the page ──────────────────────────────────────

constexpr wchar_t kBridgeScript[] = LR"JS(
(function () {
  if (!window.chrome || !window.chrome.webview) return;

  var outputListeners = [];
  var statusListeners = [];
  var pending = {};
  var seq = 0;

  window.chrome.webview.addEventListener("message", function (event) {
    var msg = event.data;
    if (!msg || typeof msg !== "object") return;

    if (msg.kind === "output") {
      outputListeners.forEach(function (fn) {
        try { fn({ level: msg.level, text: msg.text }); } catch (e) {}
      });
    } else if (msg.kind === "status") {
      statusListeners.forEach(function (fn) {
        try { fn({ ready: !!msg.ready, pid: msg.pid || 0 }); } catch (e) {}
      });
    } else if (msg.kind === "reply") {
      var entry = pending[msg.id];
      if (!entry) return;
      delete pending[msg.id];
      clearTimeout(entry.timer);
      entry.resolve({ ok: !!msg.ok, pid: msg.pid || 0, error: msg.error || "" });
    }
  });

  function call(op, payload) {
    return new Promise(function (resolve) {
      var id = ++seq;
      var timer = setTimeout(function () {
        if (!pending[id]) return;
        delete pending[id];
        resolve({ ok: false, pid: 0, error: "Timeout menunggu host." });
      }, 60000);

      pending[id] = { resolve: resolve, timer: timer };

      var msg = { kind: "req", id: id, op: op };
      if (payload) { for (var key in payload) msg[key] = payload[key]; }
      window.chrome.webview.postMessage(JSON.stringify(msg));
    });
  }

  window.exber = {
    attach: function () { return call("attach"); },
    detach: function () { return call("detach"); },
    execute: function (code) { return call("execute", { code: code }); },
    onOutput: function (fn) { if (typeof fn === "function") outputListeners.push(fn); },
    onStatus: function (fn) { if (typeof fn === "function") statusListeners.push(fn); }
  };
})();
)JS";

// ── WebView2 bootstrap ──────────────────────────────────────────────────────

void InitWebView(HWND hwnd, const std::filesystem::path& uiPath) {
    std::wstring userDataFolder;
    {
        wchar_t localAppData[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH) > 0) {
            std::filesystem::path folder =
                std::filesystem::path(localAppData) / L"EXBER" / L"WebView2";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            userDataFolder = folder.wstring();
        }
    }

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        userDataFolder.empty() ? nullptr : userDataFolder.c_str(),
        nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd, uiPath](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) {
                    MessageBoxW(hwnd,
                                L"WebView2 Runtime tidak tersedia.\n"
                                L"Install Microsoft Edge WebView2 Runtime lalu jalankan ulang.",
                                L"EXBER", MB_ICONERROR);
                    return result;
                }
                g_env = env;

                env->CreateCoreWebView2Controller(
                    hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [hwnd, uiPath](HRESULT result2,
                                       ICoreWebView2Controller* controller) -> HRESULT {
                            if (FAILED(result2) || !controller) {
                                MessageBoxW(hwnd, L"Gagal membuat WebView2 controller.",
                                            L"EXBER", MB_ICONERROR);
                                return result2;
                            }
                            g_controller = controller;
                            g_controller->get_CoreWebView2(&g_webview);
                            if (!g_webview) return E_FAIL;

                            RECT bounds{};
                            GetClientRect(hwnd, &bounds);
                            g_controller->put_Bounds(bounds);

                            ComPtr<ICoreWebView2Settings> settings;
                            if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                                settings->put_AreDevToolsEnabled(FALSE);
                                settings->put_AreDefaultContextMenusEnabled(FALSE);
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_IsZoomControlEnabled(FALSE);
                                settings->put_AreHostObjectsAllowed(FALSE);
                            }

                            EventRegistrationToken token{};
                            g_webview->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [](ICoreWebView2*,
                                       ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                        LPWSTR raw = nullptr;
                                        if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) &&
                                            raw) {
                                            HandleWebMessage(Rbx::Utf8FromWide(raw));
                                            CoTaskMemFree(raw);
                                        }
                                        return S_OK;
                                    }).Get(),
                                &token);

                            g_webview->AddScriptToExecuteOnDocumentCreated(
                                kBridgeScript,
                                Callback<
                                    ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
                                    [](HRESULT, LPCWSTR) -> HRESULT {
                                        return S_OK;
                                    }).Get());

                            wchar_t url[4096] = {};
                            DWORD urlLen = static_cast<DWORD>(std::size(url));
                            std::wstring file = uiPath.wstring();
                            if (SUCCEEDED(UrlCreateFromPathW(file.c_str(), url, &urlLen, 0))) {
                                g_webview->Navigate(url);
                            } else {
                                g_webview->Navigate(file.c_str());
                            }
                            return S_OK;
                        }).Get());
                return S_OK;
            }).Get());

    if (FAILED(hr)) {
        MessageBoxW(hwnd, L"Gagal memuat WebView2.", L"EXBER", MB_ICONERROR);
    }
}

// ── window placement ────────────────────────────────────────────────────────
//
// The window keeps the size and position the user left it at, so reopening the
// app never surprises them with a different shape.

constexpr wchar_t kPlacementKey[]   = L"Software\\EXBER\\Host";
// v2: the previous value held the maximised state that the old build forced.
constexpr wchar_t kPlacementValue[] = L"Placement2";

bool LoadPlacement(WINDOWPLACEMENT& placement) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPlacementKey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;

    DWORD type = 0;
    DWORD size = static_cast<DWORD>(sizeof(placement));
    LONG  status = RegQueryValueExW(key, kPlacementValue, nullptr, &type,
                                    reinterpret_cast<LPBYTE>(&placement), &size);
    RegCloseKey(key);

    if (status != ERROR_SUCCESS || type != REG_BINARY || size != sizeof(placement))
        return false;
    if (placement.length != sizeof(WINDOWPLACEMENT))
        return false;
    return true;
}

void SavePlacement(HWND hwnd) {
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (!GetWindowPlacement(hwnd, &placement)) return;
    if (placement.showCmd == SW_SHOWMINIMIZED) placement.showCmd = SW_SHOWNORMAL;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kPlacementKey, 0, nullptr, 0, KEY_WRITE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return;
    RegSetValueExW(key, kPlacementValue, 0, REG_BINARY,
                   reinterpret_cast<const BYTE*>(&placement),
                   static_cast<DWORD>(sizeof(placement)));
    RegCloseKey(key);
}

// ── window ──────────────────────────────────────────────────────────────────

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            if (g_controller) {
                RECT bounds{};
                GetClientRect(hwnd, &bounds);
                g_controller->put_Bounds(bounds);
            }
            return 0;

        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            // Keep the window wide enough for the single-row action bar; below
            // ~860px client the UI switches to the cramped wrapped layout.
            info->ptMinTrackSize.x = 900;
            info->ptMinTrackSize.y = 580;
            return 0;
        }

        case WM_EXBER_OUTPUT: {
            auto* m = reinterpret_cast<OutputMsg*>(lParam);
            if (m) {
                PostJsonToWeb("{\"kind\":\"output\",\"level\":\"" + JsonEscape(m->level) +
                              "\",\"text\":\"" + JsonEscape(m->text) + "\"}");
                delete m;
            }
            return 0;
        }

        case WM_EXBER_STATUS: {
            auto* m = reinterpret_cast<StatusMsg*>(lParam);
            if (m) {
                PostJsonToWeb(std::string("{\"kind\":\"status\",\"ready\":") +
                              (m->ready ? "true" : "false") +
                              ",\"pid\":" + std::to_string(m->pid) + "}");
                delete m;
            }
            return 0;
        }

        case WM_EXBER_REPLY: {
            auto* m = reinterpret_cast<ReplyMsg*>(lParam);
            if (m) {
                PostJsonToWeb(std::string("{\"kind\":\"reply\",\"id\":") +
                              std::to_string(m->id) +
                              ",\"ok\":" + (m->ok ? "true" : "false") +
                              ",\"pid\":" + std::to_string(m->pid) +
                              ",\"error\":\"" + JsonEscape(m->error) + "\"}");
                delete m;
            }
            return 0;
        }

        case WM_DESTROY:
            SavePlacement(hwnd);
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

bool CommandLineHas(const wchar_t* needle) {
    return wcsstr(GetCommandLineW(), needle) != nullptr;
}

} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    SetProcessDPIAware();
    InitLog();

    if (!CommandLineHas(L"--elevated") && !Rbx::IsElevated()) {
        wchar_t exe[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0) {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"runas";
            sei.lpFile = exe;
            sei.lpParameters = L"--elevated";
            sei.nShow = SW_SHOWNORMAL;

            if (ShellExecuteExW(&sei)) {
                if (sei.hProcess) CloseHandle(sei.hProcess);
                return 0;
            }
        }
    }

    HRESULT comInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();

    std::filesystem::path uiPath = exeDir / L"ui.html";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(
        LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    wc.hIconSm = static_cast<HICON>(
        LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, 16, 16, 0));
    wc.hbrBackground = CreateSolidBrush(RGB(27, 27, 27));
    wc.lpszClassName = kWindowClass;

    if (!RegisterClassExW(&wc)) return 1;

    // Default size follows the reference screenshot: 1128x615 outer, which is
    // client 1112x576 — wide enough that the action bar stays on one row.
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int workWidth  = workArea.right - workArea.left;
    const int workHeight = workArea.bottom - workArea.top;

    RECT frame{ 0, 0, 1112, 576 };
    AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
    int windowWidth  = frame.right - frame.left;
    int windowHeight = frame.bottom - frame.top;

    if (windowWidth > workWidth - 40)   windowWidth = workWidth - 40;
    if (windowHeight > workHeight - 40) windowHeight = workHeight - 40;

    WINDOWPLACEMENT saved{};
    saved.length = sizeof(saved);
    bool haveSaved = LoadPlacement(saved);

    if (haveSaved) {
        const int savedWidth  = saved.rcNormalPosition.right - saved.rcNormalPosition.left;
        const int savedHeight = saved.rcNormalPosition.bottom - saved.rcNormalPosition.top;

        // Ignore placements that no longer fit the current desktop (monitor
        // unplugged, resolution changed).
        const bool usable = savedWidth >= 640 && savedHeight >= 520 &&
                            saved.rcNormalPosition.left >= workArea.left - 32 &&
                            saved.rcNormalPosition.top >= workArea.top - 32 &&
                            saved.rcNormalPosition.right <= workArea.right + 32 &&
                            saved.rcNormalPosition.bottom <= workArea.bottom + 32;
        if (usable) {
            windowWidth  = savedWidth;
            windowHeight = savedHeight;
        } else {
            haveSaved = false;
        }
    }

    const int windowX = haveSaved ? saved.rcNormalPosition.left
                                  : workArea.left + (workWidth - windowWidth) / 2;
    const int windowY = haveSaved ? saved.rcNormalPosition.top
                                  : workArea.top + (workHeight - windowHeight) / 2;

    g_hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle,
                             WS_OVERLAPPEDWINDOW,
                             windowX, windowY, windowWidth, windowHeight,
                             nullptr, nullptr, hInstance, nullptr);
    if (!g_hwnd) return 1;

    // Dark caption bar so the native frame blends with the editor theme.
    BOOL useDarkCaption = TRUE;
    DwmSetWindowAttribute(g_hwnd, 20, &useDarkCaption, sizeof(useDarkCaption));
    DwmSetWindowAttribute(g_hwnd, 19, &useDarkCaption, sizeof(useDarkCaption));

    if (haveSaved) {
        SetWindowPlacement(g_hwnd, &saved);
    } else {
        (void)nCmdShow;
    }
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_hwnd);

    std::error_code ec;
    if (!std::filesystem::exists(uiPath, ec)) {
        MessageBoxW(g_hwnd,
                    L"ui.html tidak ditemukan di folder aplikasi.\n"
                    L"Pastikan file UI ikut di-extract bersama exe.",
                    L"EXBER", MB_ICONERROR);
    }

    InitWebView(g_hwnd, uiPath);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    {
        std::lock_guard<std::mutex> lock(g_processMtx);
        if (g_process) g_process->Detach();
    }

    if (g_controller) g_controller->Close();
    g_webview.Reset();
    g_controller.Reset();
    g_env.Reset();

    if (SUCCEEDED(comInit)) CoUninitialize();

    return static_cast<int>(msg.wParam);
}
