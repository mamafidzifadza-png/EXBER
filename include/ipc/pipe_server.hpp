#pragma once
#include <Windows.h>
#include <string>
#include <functional>
#include <thread>
#include <atomic>
#include <vector>
#include <mutex>
#include <memory>
#include <cstdint>
#include <cstdio>

// ─────────────────────────────────────────────────────────────────────────────
//  IPC via Named Pipes
//
//  Arsitektur:
//    UI (Electron)  ←──pipe──→  Payload DLL (dalam Roblox)
//
//  Pipe name: \\.\pipe\EXBER_[PID]
//
//  Protocol (line-based JSON):
//    UI → DLL:   {"type":"execute","code":"print('hi')"}
//    UI → DLL:   {"type":"ping"}
//    UI → DLL:   {"type":"clear"}
//    DLL → UI:   {"type":"output","text":"hi","level":"info"}
//    DLL → UI:   {"type":"pong","version":"1.0.8","unc":100}
//    DLL → UI:   {"type":"status","ready":true,"pid":1234}
//    DLL → UI:   {"type":"exec_result","success":true,"error":""}
// ─────────────────────────────────────────────────────────────────────────────

namespace IPC {

constexpr DWORD PIPE_BUFFER_SIZE = 65536;  // 64KB
constexpr DWORD PIPE_TIMEOUT_MS  = 5000;

// ─────────────────────────────────────────────────────────────────────────────
//  Simple JSON builder (tidak perlu library external)
// ─────────────────────────────────────────────────────────────────────────────
class JsonBuilder {
public:
    static std::string Output(const std::string& text, const std::string& level = "info") {
        return R"({"type":"output","text":")" + Escape(text) +
               R"(","level":")" + level + R"("})";
    }

    static std::string Pong(const std::string& version, int uncPct) {
        return R"({"type":"pong","version":")" + version +
               R"(","unc":)" + std::to_string(uncPct) + "}";
    }

    static std::string Status(bool ready, DWORD pid) {
        return R"({"type":"status","ready":)" + std::string(ready ? "true" : "false") +
               R"(,"pid":)" + std::to_string(pid) + "}";
    }

    static std::string ExecResult(bool ok, const std::string& err = "") {
        return R"({"type":"exec_result","success":)" + std::string(ok ? "true" : "false") +
               R"(,"error":")" + Escape(err) + R"("})";
    }

private:
    static std::string Escape(const std::string& s) {
        std::string out;
        out.reserve(s.size() + 8);
        for (char c : s) {
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                default:
                    if ((uint8_t)c < 0x20) {
                        char buf[8];
                        sprintf_s(buf, "\\u%04x", (uint8_t)c);
                        out += buf;
                    } else {
                        out += c;
                    }
            }
        }
        return out;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
//  Minimal JSON parser — hanya untuk kebutuhan kita
// ─────────────────────────────────────────────────────────────────────────────
class JsonParser {
public:
    // Ambil value dari key string di JSON object flat
    // Contoh: GetString(R"({"type":"execute","code":"..."})", "type") → "execute"
    static std::string GetString(const std::string& json, const std::string& key) {
        std::string needle = "\"" + key + "\":\"";
        size_t pos = json.find(needle);
        if (pos == std::string::npos) return {};
        pos += needle.size();
        std::string val;
        bool esc = false;
        while (pos < json.size()) {
            char c = json[pos++];
            if (esc) {
                switch (c) {
                    case '"':  val += '"';  break;
                    case '\\': val += '\\'; break;
                    case 'n':  val += '\n'; break;
                    case 'r':  val += '\r'; break;
                    case 't':  val += '\t'; break;
                    default:   val += c;
                }
                esc = false;
            } else if (c == '\\') {
                esc = true;
            } else if (c == '"') {
                break;
            } else {
                val += c;
            }
        }
        return val;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
//  PipeServer — jalankan di dalam Payload DLL
//  Buat pipe, terima koneksi dari UI, proses pesan
// ─────────────────────────────────────────────────────────────────────────────
class PipeServer {
public:
    // Callback saat menerima execute command dari UI
    using ExecuteCallback = std::function<std::string(const std::string& code)>;

    PipeServer();
    ~PipeServer();

    bool Start(ExecuteCallback execCb);
    void Stop();
    bool IsRunning() const { return m_running; }

    // Kirim output/log ke UI (semua connected client)
    void SendOutput(const std::string& text, const std::string& level = "info");
    void SendStatus(bool ready);

    static std::string GetPipeName() {
        return R"(\\.\pipe\EXBER_)" + std::to_string(GetCurrentProcessId());
    }

private:
    std::atomic<bool>       m_running{ false };
    std::thread             m_listenThread;
    ExecuteCallback         m_execCb;

    struct Client {
        HANDLE pipe;
        std::thread thread;
        std::atomic<bool> alive{ true };
    };
    std::vector<std::shared_ptr<Client>> m_clients;
    std::mutex                           m_clientsMtx;

    void ListenLoop();
    void ClientLoop(std::shared_ptr<Client> client);
    void HandleMessage(std::shared_ptr<Client> client, const std::string& msg);
    bool WriteToClient(HANDLE pipe, const std::string& msg);
    void BroadcastToAll(const std::string& msg);
};

// ─────────────────────────────────────────────────────────────────────────────
//  PipeClient — dipakai oleh UI (Electron/WPF) untuk connect ke DLL
// ─────────────────────────────────────────────────────────────────────────────
class PipeClient {
public:
    PipeClient();
    ~PipeClient();

    // Connect ke DLL di proses Roblox
    bool Connect(DWORD robloxPid, DWORD timeoutMs = 10000);
    void Disconnect();
    bool IsConnected() const { return m_pipe != INVALID_HANDLE_VALUE; }

    // Kirim pesan ke DLL
    bool SendExecute(const std::string& code);
    bool SendPing();
    bool SendClear();

    // Callback saat menerima pesan dari DLL
    using MessageCallback = std::function<void(const std::string& type,
                                                const std::string& json)>;
    void SetMessageCallback(MessageCallback cb) { m_msgCb = cb; }

    void StartReceiving();

private:
    HANDLE          m_pipe{ INVALID_HANDLE_VALUE };
    std::thread     m_recvThread;
    std::atomic<bool> m_running{ false };
    MessageCallback m_msgCb;

    bool SendRaw(const std::string& json);
    void ReceiveLoop();
};

} // namespace IPC
