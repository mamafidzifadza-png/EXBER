// ─────────────────────────────────────────────────────────────────────────────
//  EXBER desktop host — Win32 window + WebView2
//
//  The window is a thin shell: it renders "EXBER — Script Hub UI.html" in a
//  WebView2 control and forwards the page's window.exber calls to the injector
//  and the payload's named pipe.
//
//    JS  → host : { kind:"req", id, op:"attach"|"detach"|"execute", code? }
//    host → JS  : { kind:"reply", id, ok, pid, error }
//    host → JS  : { kind:"output", level, text }
//    host → JS  : { kind:"status", ready, pid }
// ─────────────────────────────────────────────────────────────────────────────

#include <Windows.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <wrl.h>
#include <WebView2.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

#include "injector.hpp"
#include "ipc/pipe_server.hpp"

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

IPC::PipeClient      g_pipe;
std::mutex           g_pipeMtx;
std::atomic<bool>    g_attached{ false };
std::atomic<bool>    g_attaching{ false };
std::atomic<int>     g_pendingExec{ 0 };
std::atomic<int>     g_nextExecId{ 1 };
std::atomic<DWORD>   g_robloxPid{ 0 };
std::filesystem::path g_dllPath;

// ── small string helpers ────────────────────────────────────────────────────

std::string WideToUtf8(const wchar_t* wide) {
    if (!wide) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out;
    out.resize(static_cast<size_t>(len));
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), len, nullptr, nullptr);
    out.resize(static_cast<size_t>(len - 1));
    return out;
}

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                  nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), len);
    return out;
}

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
                    char buf[8];
                    sprintf_s(buf, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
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

// ── host → page pushes (any thread) ─────────────────────────────────────────

void PostJsonToWeb(const std::string& json) {
    if (!g_webview) return;
    std::wstring wide = Utf8ToWide(json);
    g_webview->PostWebMessageAsJson(wide.c_str());
}

void PushOutput(const std::string& level, const std::string& text) {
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
    if (!ok) PushOutput("error", error);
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

    std::filesystem::path dllPath = g_dllPath;

    std::thread([reqId, dllPath]() {
        PushOutput("info", "Attach: mencari RobloxPlayerBeta.exe...");

        DWORD pid = RbxExecutor::ProcessHelper::FindPID(L"RobloxPlayerBeta.exe");
        if (pid == 0) {
            FinishAttach(reqId, false, 0,
                         "RobloxPlayerBeta.exe tidak berjalan. Buka Roblox dulu.");
            return;
        }

        std::error_code ec;
        if (dllPath.empty() || !std::filesystem::exists(dllPath, ec)) {
            FinishAttach(reqId, false, 0,
                         "exber_payload.dll tidak ditemukan di folder aplikasi.");
            return;
        }

        PushOutput("info", "Attach: PID " + std::to_string(pid) + ", memetakan payload...");

        RbxExecutor::InjectorConfig cfg;
        cfg.method        = RbxExecutor::InjectionMethod::ManualMap;
        cfg.eraseHeaders  = true;
        cfg.randomizeBase = true;
        cfg.unlinkModule  = true;
        cfg.callDllMain   = true;
        cfg.timeout       = 8000;

        RbxExecutor::Injector injector(cfg);
        injector.SetStatusCallback([](const std::string& msg) {
            PushOutput("info", msg);
        });

        RbxExecutor::InjectResult result = injector.Inject(pid, dllPath);
        if (!result.success) {
            FinishAttach(reqId, false, 0, "Inject gagal: " + result.message);
            return;
        }

        PushOutput("ok", "Payload terpasang. Menunggu pipe...");

        bool connected = false;
        {
            std::lock_guard<std::mutex> lock(g_pipeMtx);
            g_pipe.Disconnect();
            connected = g_pipe.Connect(pid, 15000);
            if (connected) g_pipe.StartReceiving();
        }

        if (!connected) {
            FinishAttach(reqId, false, 0,
                         "Inject sukses tapi pipe tidak muncul. Cek log payload.");
            return;
        }

        g_robloxPid = pid;
        g_attached  = true;
        g_attaching = false;

        Reply(reqId, true, pid, "");
        PushStatus(true, pid);
        PushOutput("ok", "Terhubung ke payload di PID " + std::to_string(pid) + ".");
    }).detach();
}

void StartExecute(int reqId, const std::string& code) {
    if (!g_attached.load()) {
        Reply(reqId, false, 0, "Belum attach.");
        return;
    }
    if (code.empty()) {
        Reply(reqId, false, 0, "Script kosong.");
        return;
    }

    std::lock_guard<std::mutex> lock(g_pipeMtx);
    if (!g_pipe.IsConnected()) {
        Reply(reqId, false, 0, "Pipe tidak terhubung.");
        return;
    }

    int previous = g_pendingExec.exchange(reqId);
    if (previous) Reply(previous, false, 0, "Dibatalkan oleh eksekusi baru.");

    if (!g_pipe.SendExecute(code)) {
        g_pendingExec.store(0);
        Reply(reqId, false, 0, "Gagal mengirim script ke payload.");
    }
}

void DoDetach(int reqId) {
    g_attached = false;
    int pending = g_pendingExec.exchange(0);

    std::thread([reqId, pending]() {
        {
            std::lock_guard<std::mutex> lock(g_pipeMtx);
            g_pipe.Disconnect();
        }
        g_robloxPid = 0;

        if (pending) Reply(pending, false, 0, "Detached");
        Reply(reqId, true, 0, "");
        PushStatus(false, 0);
        PushOutput("info", "Detach: koneksi pipe ditutup.");
    }).detach();
}

void HandleWebMessage(const std::string& raw) {
    int id = ParseIntKey(raw, "id");
    std::string op = IPC::JsonParser::GetString(raw, "op");

    if (op == "attach") {
        StartAttach(id);
    } else if (op == "detach") {
        DoDetach(id);
    } else if (op == "execute") {
        StartExecute(id, IPC::JsonParser::GetString(raw, "code"));
    } else {
        Reply(id, false, 0, "Operasi tidak dikenal: " + op);
    }
}

// ── payload pipe → host ─────────────────────────────────────────────────────

void OnPipeMessage(const std::string& type, const std::string& json) {
    if (type == "output") {
        std::string text  = IPC::JsonParser::GetString(json, "text");
        std::string level = IPC::JsonParser::GetString(json, "level");
        if (level.empty()) level = "info";
        PushOutput(level, text);
    } else if (type == "status") {
        bool ready = json.find("\"ready\":true") != std::string::npos;
        DWORD pid  = static_cast<DWORD>(ParseIntKey(json, "pid"));
        if (ready) g_attached = true;
        PushStatus(ready, pid);
    } else if (type == "exec_result") {
        int id = g_pendingExec.exchange(0);
        if (id == 0) return;
        bool ok = json.find("\"success\":true") != std::string::npos;
        std::string error = IPC::JsonParser::GetString(json, "error");
        Reply(id, ok, 0, error);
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
                                            HandleWebMessage(WideToUtf8(raw));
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

    if (!CommandLineHas(L"--elevated") && !RbxExecutor::ProcessHelper::IsElevated()) {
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

    g_dllPath = exeDir / L"exber_payload.dll";
    std::filesystem::path uiPath = exeDir / L"ui.html";

    g_pipe.SetMessageCallback([](const std::string& type, const std::string& json) {
        OnPipeMessage(type, json);
    });

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(27, 27, 27));
    wc.lpszClassName = kWindowClass;

    if (!RegisterClassExW(&wc)) return 1;

    int width = 1280;
    int height = 800;
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);

    g_hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle,
                             WS_OVERLAPPEDWINDOW,
                             (screenW - width) / 2, (screenH - height) / 2,
                             width, height,
                             nullptr, nullptr, hInstance, nullptr);
    if (!g_hwnd) return 1;

    ShowWindow(g_hwnd, nCmdShow);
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
        std::lock_guard<std::mutex> lock(g_pipeMtx);
        g_pipe.Disconnect();
    }

    if (g_controller) g_controller->Close();
    g_webview.Reset();
    g_controller.Reset();
    g_env.Reset();

    if (SUCCEEDED(comInit)) CoUninitialize();

    return static_cast<int>(msg.wParam);
}
