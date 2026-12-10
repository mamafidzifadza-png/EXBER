#include "bridge/bridge.hpp"

#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "rbx/process.hpp"

namespace Exber::Bridge {
namespace {

// ── flat JSON helpers (same shape as the host's request parser) ──────────────

std::string ReadString(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};

    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
                                 json[pos] == '\r' || json[pos] == '\n'))
        pos++;
    if (pos >= json.size() || json[pos] != ':') return {};
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
                                 json[pos] == '\r' || json[pos] == '\n'))
        pos++;
    if (pos >= json.size() || json[pos] != '"') return {};
    pos++;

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
                case '/':  value += '/';  break;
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

int ReadInt(const std::string& json, const char* key, int fallback) {
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return fallback;

    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) pos++;
    if (pos >= json.size() || json[pos] != ':') return fallback;
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) pos++;

    int value = std::atoi(json.c_str() + pos);
    return value > 0 ? value : fallback;
}

// ── small helpers ───────────────────────────────────────────────────────────

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

void ReplaceAll(std::string& text, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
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

std::string Base64Encode(const std::string& input) {
    static const char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);

    size_t i = 0;
    while (i + 2 < input.size()) {
        unsigned value = (static_cast<unsigned char>(input[i]) << 16) |
                         (static_cast<unsigned char>(input[i + 1]) << 8) |
                         static_cast<unsigned char>(input[i + 2]);
        out += kTable[(value >> 18) & 0x3F];
        out += kTable[(value >> 12) & 0x3F];
        out += kTable[(value >> 6) & 0x3F];
        out += kTable[value & 0x3F];
        i += 3;
    }

    const size_t rest = input.size() - i;
    if (rest == 1) {
        unsigned value = static_cast<unsigned char>(input[i]) << 16;
        out += kTable[(value >> 18) & 0x3F];
        out += kTable[(value >> 12) & 0x3F];
        out += "==";
    } else if (rest == 2) {
        unsigned value = (static_cast<unsigned char>(input[i]) << 16) |
                         (static_cast<unsigned char>(input[i + 1]) << 8);
        out += kTable[(value >> 18) & 0x3F];
        out += kTable[(value >> 12) & 0x3F];
        out += kTable[(value >> 6) & 0x3F];
        out += '=';
    }
    return out;
}

std::string ExpandTemplate(std::string text, const std::string& code, std::uint32_t pid,
                           const std::string& name, bool codeIsJson) {
    ReplaceAll(text, "{code}", codeIsJson ? JsonEscape(code) : code);
    ReplaceAll(text, "{pid}", std::to_string(pid));
    ReplaceAll(text, "{name}", name);
    return text;
}

// ── transports ──────────────────────────────────────────────────────────────

Result SendPipe(const Config& config, const std::string& payload) {
    Result result;

    std::wstring pipe = Rbx::WideFromUtf8(config.pipeName);
    if (pipe.empty()) {
        result.error = "pipe kosong di bridge.json";
        return result;
    }

    if (!WaitNamedPipeW(pipe.c_str(), static_cast<DWORD>(config.timeoutMs))) {
        result.error = "pipe tidak tersedia (" + Rbx::Utf8FromWide(pipe) + ")";
        return result;
    }

    HANDLE handle = CreateFileW(pipe.c_str(), GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        char buf[64] = {};
        sprintf_s(buf, "CreateFile gagal (error %lu)", GetLastError());
        result.error = buf;
        return result;
    }

    const char* data = payload.data();
    size_t remaining = payload.size();
    bool   ok = true;
    while (remaining > 0) {
        DWORD written = 0;
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 0x10000));
        if (!WriteFile(handle, data, chunk, &written, nullptr) || written == 0) {
            char buf[64] = {};
            sprintf_s(buf, "WriteFile gagal (error %lu)", GetLastError());
            result.error = buf;
            ok = false;
            break;
        }
        data += written;
        remaining -= written;
    }
    CloseHandle(handle);

    if (!ok) return result;

    result.ok = true;
    result.detail = std::to_string(payload.size()) + " B ke " + Rbx::Utf8FromWide(pipe);
    return result;
}

struct HttpTarget {
    std::wstring  host;
    std::wstring  path;
    INTERNET_PORT port = 0;
    bool          secure = false;
};

// WinHttpCrackUrl's component struct differs between SDK versions (lpsz/lwsz
// members), so the URL is split by hand instead.
bool ParseHttpUrl(const std::wstring& url, HttpTarget& out) {
    std::wstring rest = url;
    if (rest.rfind(L"https://", 0) == 0) {
        out.secure = true;
        rest.erase(0, 8);
    } else if (rest.rfind(L"http://", 0) == 0) {
        rest.erase(0, 7);
    } else {
        return false;
    }

    const size_t slash = rest.find(L'/');
    std::wstring authority = rest.substr(0, slash);
    out.path = (slash == std::wstring::npos) ? L"/" : rest.substr(slash);
    if (authority.empty()) return false;

    std::wstring portText;
    if (authority.front() == L'[') {
        const size_t close = authority.find(L']');
        if (close == std::wstring::npos) return false;
        out.host = authority.substr(1, close - 1);
        const std::wstring tail = authority.substr(close + 1);
        if (!tail.empty()) {
            if (tail.front() != L':') return false;
            portText = tail.substr(1);
        }
    } else {
        const size_t colon = authority.rfind(L':');
        if (colon != std::wstring::npos) {
            out.host = authority.substr(0, colon);
            portText = authority.substr(colon + 1);
        } else {
            out.host = authority;
        }
    }
    if (out.host.empty()) return false;

    if (portText.empty()) {
        out.port = static_cast<INTERNET_PORT>(out.secure ? 443 : 80);
        return true;
    }

    wchar_t* end = nullptr;
    const unsigned long value = std::wcstoul(portText.c_str(), &end, 10);
    if (!end || *end != L'\0' || value == 0 || value > 65535) return false;
    out.port = static_cast<INTERNET_PORT>(value);
    return true;
}

Result SendHttp(const Config& config, const std::string& url, const std::string& body) {
    Result result;

    std::wstring wideUrl = Rbx::WideFromUtf8(url);
    std::wstring wideMethod = Rbx::WideFromUtf8(config.method.empty() ? "POST" : config.method);
    std::wstring wideContentType =
        Rbx::WideFromUtf8(config.contentType.empty() ? "text/plain" : config.contentType);

    HINTERNET session = WinHttpOpen(L"EXBER/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        result.error = "WinHttpOpen gagal";
        return result;
    }

    const int timeout = config.timeoutMs > 0 ? config.timeoutMs : 5000;
    WinHttpSetTimeouts(session, timeout, timeout, timeout, timeout);

    HttpTarget target;
    if (!ParseHttpUrl(wideUrl, target)) {
        result.error = "URL tidak valid: " + url;
        WinHttpCloseHandle(session);
        return result;
    }

    HINTERNET connect = WinHttpConnect(session, target.host.c_str(), target.port, 0);
    HINTERNET request = connect ? WinHttpOpenRequest(
                                      connect, wideMethod.c_str(), target.path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      target.secure ? WINHTTP_FLAG_SECURE : 0)
                                : nullptr;
    if (!connect || !request) {
        result.error = "Tidak bisa membuka koneksi ke " + Rbx::Utf8FromWide(target.host);
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return result;
    }

    std::wstring headers = L"Content-Type: " + wideContentType + L"\r\n";
    BOOL sent = WinHttpSendRequest(request, headers.c_str(),
                                   static_cast<DWORD>(headers.size()), // header length
                                   const_cast<char*>(body.data()),
                                   static_cast<DWORD>(body.size()),
                                   static_cast<DWORD>(body.size()), 0);
    if (sent) sent = WinHttpReceiveResponse(request, nullptr);
    if (!sent) {
        char buf[64] = {};
        sprintf_s(buf, "kirim gagal (error %lu)", GetLastError());
        result.error = buf;
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return result;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(request,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                        WINHTTP_NO_HEADER_INDEX);

    std::string response;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
        std::vector<char> chunk(std::min<DWORD>(available, 4096));
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), static_cast<DWORD>(chunk.size()), &read))
            break;
        if (read == 0) break;
        response.append(chunk.data(), read);
        if (response.size() > 4096) break;
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);

    if (status >= 200 && status < 300) {
        result.ok = true;
        result.detail = "HTTP " + std::to_string(status);
        if (!response.empty()) result.detail += " — " + response.substr(0, 200);
        return result;
    }

    result.error = "HTTP " + std::to_string(status);
    if (!response.empty()) result.error += " — " + response.substr(0, 200);
    return result;
}

Result SendFolder(const Config& config, const std::string& payload) {
    Result result;

    if (config.folder.empty()) {
        result.error = "folder kosong di bridge.json";
        return result;
    }

    std::filesystem::path dir = Rbx::WideFromUtf8(config.folder);
    if (dir.is_relative()) {
        wchar_t module[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, module, static_cast<DWORD>(std::size(module))))
            dir = std::filesystem::path(module).parent_path() / dir;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    SYSTEMTIME now{};
    GetLocalTime(&now);

    wchar_t name[64] = {};
    swprintf_s(name, L"exber_%04u%02u%02u_%02u%02u%02u_%03u.lua",
               now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
               now.wMilliseconds);

    std::filesystem::path file = dir / name;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        result.error = "tidak bisa menulis ke " + Rbx::Utf8FromWide(dir.wstring());
        return result;
    }
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.close();

    result.ok = true;
    result.detail = Rbx::Utf8FromWide(file.wstring());
    return result;
}

} // namespace

bool LoadConfig(const std::filesystem::path& path, Config& config) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;

    std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (json.empty()) return false;

    Config loaded;
    const std::string type = Lower(ReadString(json, "type"));

    loaded.pipeName    = ReadString(json, "pipe");
    loaded.url         = ReadString(json, "url");
    loaded.folder      = ReadString(json, "folder");
    loaded.base64      = Lower(ReadString(json, "encoding")) == "base64";
    loaded.timeoutMs   = ReadInt(json, "timeout_ms", 5000);

    const std::string method = ReadString(json, "method");
    if (!method.empty()) loaded.method = method;
    const std::string body = ReadString(json, "body");
    if (!body.empty()) loaded.body = body;
    const std::string contentType = ReadString(json, "content_type");
    if (!contentType.empty()) loaded.contentType = contentType;

    if (type == "http") {
        loaded.kind = Kind::Http;
        if (loaded.url.empty()) return false;
    } else if (type == "pipe") {
        loaded.kind = Kind::Pipe;
        if (loaded.pipeName.empty()) return false;
    } else if (type == "folder") {
        loaded.kind = Kind::Folder;
        if (loaded.folder.empty()) return false;
    } else {
        loaded.kind = Kind::None;
    }

    config = loaded;
    return true;
}

std::string Describe(const Config& config) {
    switch (config.kind) {
        case Kind::Http:
            return "http " + config.method + " " + config.url;
        case Kind::Pipe:
            return "pipe " + config.pipeName + (config.base64 ? " (base64)" : "");
        case Kind::Folder:
            return "folder " + config.folder;
        case Kind::None:
        default:
            return "tidak aktif";
    }
}

Result Execute(const Config& config, const std::string& code, std::uint32_t pid,
               const std::string& scriptName) {
    if (config.kind == Kind::None) {
        Result result;
        result.error = "bridge tidak aktif";
        return result;
    }
    if (code.empty()) {
        Result result;
        result.error = "script kosong";
        return result;
    }

    const bool jsonBody = Lower(config.contentType).find("json") != std::string::npos;

    switch (config.kind) {
        case Kind::Pipe: {
            std::string payload = code;
            if (config.base64) payload = Base64Encode(payload);
            return SendPipe(config, payload);
        }
        case Kind::Http: {
            const std::string url =
                ExpandTemplate(config.url, code, pid, scriptName, false);
            const std::string body =
                ExpandTemplate(config.body, code, pid, scriptName, jsonBody);
            return SendHttp(config, url, body);
        }
        case Kind::Folder:
            return SendFolder(config, code);
        case Kind::None:
        default:
            break;
    }

    Result result;
    result.error = "jenis bridge tidak dikenal";
    return result;
}

} // namespace Exber::Bridge
