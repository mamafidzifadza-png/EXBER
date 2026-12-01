#include "ipc/pipe_server.hpp"
#include <algorithm>
#include <chrono>

namespace IPC {

// ─────────────────────────────────────────────────────────────────────────────
//  PipeServer
// ─────────────────────────────────────────────────────────────────────────────

PipeServer::PipeServer() = default;

PipeServer::~PipeServer() {
    Stop();
}

bool PipeServer::Start(ExecuteCallback execCb) {
    if (m_running) return true;
    m_execCb  = execCb;
    m_running = true;
    m_listenThread = std::thread(&PipeServer::ListenLoop, this);
    return true;
}

void PipeServer::Stop() {
    m_running = false;

    // Tutup semua client
    {
        std::lock_guard<std::mutex> lock(m_clientsMtx);
        for (auto& c : m_clients) {
            c->alive = false;
            if (c->pipe != INVALID_HANDLE_VALUE)
                DisconnectNamedPipe(c->pipe);
        }
        m_clients.clear();
    }

    // Buat koneksi dummy untuk unblock ConnectNamedPipe
    HANDLE dummy = CreateFileA(GetPipeName().c_str(),
                                GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (dummy != INVALID_HANDLE_VALUE) CloseHandle(dummy);

    if (m_listenThread.joinable()) m_listenThread.join();
}

// ─────────────────────────────────────────────────────────────────────────────
//  ListenLoop — accept loop utama
// ─────────────────────────────────────────────────────────────────────────────
void PipeServer::ListenLoop() {
    std::string pipeName = GetPipeName();

    while (m_running) {
        // Buat instance pipe baru untuk koneksi berikutnya
        HANDLE hPipe = CreateNamedPipeA(
            pipeName.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            PIPE_BUFFER_SIZE,
            PIPE_BUFFER_SIZE,
            PIPE_TIMEOUT_MS,
            nullptr);

        if (hPipe == INVALID_HANDLE_VALUE) {
            Sleep(500);
            continue;
        }

        // Tunggu client connect
        OVERLAPPED ov{};
        ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        ConnectNamedPipe(hPipe, &ov);

        // Tunggu dengan timeout
        DWORD waitResult = WaitForSingleObject(ov.hEvent, 500);
        CloseHandle(ov.hEvent);

        if (!m_running) {
            CloseHandle(hPipe);
            break;
        }

        if (waitResult == WAIT_TIMEOUT) {
            // Tidak ada client — coba lagi
            DisconnectNamedPipe(hPipe);
            CloseHandle(hPipe);
            continue;
        }

        // Client tersambung — spawn thread untuk handle
        auto client = std::make_shared<Client>();
        client->pipe  = hPipe;

        {
            std::lock_guard<std::mutex> lock(m_clientsMtx);
            m_clients.push_back(client);
        }

        client->thread = std::thread(&PipeServer::ClientLoop, this, client);
        client->thread.detach();

        // Kirim status immediately
        WriteToClient(client->pipe,
                      JsonBuilder::Status(true, GetCurrentProcessId()));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  ClientLoop — handle satu koneksi client
// ─────────────────────────────────────────────────────────────────────────────
void PipeServer::ClientLoop(std::shared_ptr<Client> client) {
    char buf[PIPE_BUFFER_SIZE];

    while (m_running && client->alive) {
        DWORD bytesRead = 0;
        BOOL ok = ReadFile(client->pipe, buf, sizeof(buf) - 1, &bytesRead, nullptr);

        if (!ok || bytesRead == 0) {
            // Client disconnect
            break;
        }

        buf[bytesRead] = '\0';
        std::string msg(buf, bytesRead);

        HandleMessage(client, msg);
    }

    client->alive = false;
    DisconnectNamedPipe(client->pipe);
    CloseHandle(client->pipe);
    client->pipe = INVALID_HANDLE_VALUE;

    // Hapus dari list
    std::lock_guard<std::mutex> lock(m_clientsMtx);
    m_clients.erase(
        std::remove_if(m_clients.begin(), m_clients.end(),
            [&](const auto& c) { return c.get() == client.get(); }),
        m_clients.end());
}

// ─────────────────────────────────────────────────────────────────────────────
//  HandleMessage — parse dan proses pesan dari UI
// ─────────────────────────────────────────────────────────────────────────────
void PipeServer::HandleMessage(std::shared_ptr<Client> client,
                                const std::string& msg) {
    std::string type = JsonParser::GetString(msg, "type");

    if (type == "execute") {
        std::string code = JsonParser::GetString(msg, "code");
        if (code.empty()) {
            WriteToClient(client->pipe,
                JsonBuilder::ExecResult(false, "Empty script"));
            return;
        }

        // Delegate ke executor (akan dijadwalkan ke scheduler tick)
        std::string result = m_execCb ? m_execCb(code) : "no executor";
        bool ok = (result == "OK");
        WriteToClient(client->pipe,
            JsonBuilder::ExecResult(ok, ok ? "" : result));

    } else if (type == "ping") {
        WriteToClient(client->pipe,
            JsonBuilder::Pong("1.0.8", 100));

    } else if (type == "status_req") {
        WriteToClient(client->pipe,
            JsonBuilder::Status(true, GetCurrentProcessId()));

    } else if (type == "clear") {
        // Executor clear — tidak ada state untuk di-clear saat ini
        WriteToClient(client->pipe,
            JsonBuilder::Output("Console dibersihkan", "info"));
    }
    // Type tidak dikenal — abaikan
}

// ─────────────────────────────────────────────────────────────────────────────
//  WriteToClient — kirim satu pesan JSON ke client (append newline sebagai delimiter)
// ─────────────────────────────────────────────────────────────────────────────
bool PipeServer::WriteToClient(HANDLE pipe, const std::string& msg) {
    if (pipe == INVALID_HANDLE_VALUE) return false;
    std::string data = msg + "\n";
    DWORD written = 0;
    return WriteFile(pipe, data.c_str(), (DWORD)data.size(), &written, nullptr)
           && written == data.size();
}

void PipeServer::BroadcastToAll(const std::string& msg) {
    std::lock_guard<std::mutex> lock(m_clientsMtx);
    for (auto& c : m_clients) {
        if (c->alive && c->pipe != INVALID_HANDLE_VALUE)
            WriteToClient(c->pipe, msg);
    }
}

void PipeServer::SendOutput(const std::string& text, const std::string& level) {
    BroadcastToAll(JsonBuilder::Output(text, level));
}

void PipeServer::SendStatus(bool ready) {
    BroadcastToAll(JsonBuilder::Status(ready, GetCurrentProcessId()));
}

// ─────────────────────────────────────────────────────────────────────────────
//  PipeClient (dipakai di sisi UI / injector launcher)
// ─────────────────────────────────────────────────────────────────────────────

PipeClient::PipeClient() = default;

PipeClient::~PipeClient() {
    Disconnect();
}

bool PipeClient::Connect(DWORD robloxPid, DWORD timeoutMs) {
    std::string pipeName = R"(\\.\pipe\EXBER_)" + std::to_string(robloxPid);

    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(timeoutMs);

    while (std::chrono::steady_clock::now() < deadline) {
        m_pipe = CreateFileA(pipeName.c_str(),
                              GENERIC_READ | GENERIC_WRITE,
                              0, nullptr, OPEN_EXISTING, 0, nullptr);

        if (m_pipe != INVALID_HANDLE_VALUE) break;

        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeA(pipeName.c_str(), 200);
        } else if (err == ERROR_FILE_NOT_FOUND) {
            Sleep(200); // Pipe belum dibuat — tunggu inject
        } else {
            return false; // Error lain
        }
    }

    if (m_pipe == INVALID_HANDLE_VALUE) return false;

    // Switch ke message mode
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(m_pipe, &mode, nullptr, nullptr);

    return true;
}

void PipeClient::Disconnect() {
    m_running = false;
    if (m_pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(m_pipe);
        m_pipe = INVALID_HANDLE_VALUE;
    }
    if (m_recvThread.joinable()) m_recvThread.join();
}

bool PipeClient::SendRaw(const std::string& json) {
    if (m_pipe == INVALID_HANDLE_VALUE) return false;
    std::string data = json + "\n";
    DWORD written = 0;
    return WriteFile(m_pipe, data.c_str(), (DWORD)data.size(), &written, nullptr);
}

bool PipeClient::SendExecute(const std::string& code) {
    // Escape code untuk JSON
    std::string escaped;
    for (char c : code) {
        if (c == '"')       escaped += "\\\"";
        else if (c == '\\') escaped += "\\\\";
        else if (c == '\n') escaped += "\\n";
        else if (c == '\r') escaped += "\\r";
        else                escaped += c;
    }
    return SendRaw(R"({"type":"execute","code":")" + escaped + R"("})");
}

bool PipeClient::SendPing() {
    return SendRaw(R"({"type":"ping"})");
}

bool PipeClient::SendClear() {
    return SendRaw(R"({"type":"clear"})");
}

void PipeClient::StartReceiving() {
    m_running = true;
    m_recvThread = std::thread(&PipeClient::ReceiveLoop, this);
}

void PipeClient::ReceiveLoop() {
    char buf[PIPE_BUFFER_SIZE];
    std::string partial; // buffer untuk pesan parsial

    while (m_running && m_pipe != INVALID_HANDLE_VALUE) {
        DWORD bytesRead = 0;
        BOOL ok = ReadFile(m_pipe, buf, sizeof(buf) - 1, &bytesRead, nullptr);

        if (!ok || bytesRead == 0) {
            if (GetLastError() == ERROR_MORE_DATA) continue; // baca lagi
            break; // disconnect
        }

        buf[bytesRead] = '\0';
        partial += std::string(buf, bytesRead);

        // Split by newline (message delimiter)
        size_t pos;
        while ((pos = partial.find('\n')) != std::string::npos) {
            std::string line = partial.substr(0, pos);
            partial = partial.substr(pos + 1);

            if (line.empty()) continue;

            if (m_msgCb) {
                std::string type = JsonParser::GetString(line, "type");
                m_msgCb(type, line);
            }
        }
    }

    m_running = false;
}

} // namespace IPC
