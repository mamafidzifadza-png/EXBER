#include "rbx/process.hpp"

#include <Psapi.h>
#include <TlHelp32.h>

#include <cstdio>
#include <iterator>
#include <vector>

#pragma comment(lib, "Psapi.lib")
#pragma comment(lib, "Version.lib")

namespace Rbx {

namespace {

std::wstring FileVersionString(const std::wstring& path) {
    DWORD handle = 0;
    DWORD size   = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) return {};

    std::vector<BYTE> buffer(size);
    if (!GetFileVersionInfoW(path.c_str(), handle, size, buffer.data())) return {};

    // Prefer the human readable FileVersion string.
    struct LangCodePage {
        WORD language;
        WORD codePage;
    };
    LangCodePage* translations = nullptr;
    UINT          translationBytes = 0;
    if (VerQueryValueW(buffer.data(), L"\\VarFileInfo\\Translation",
                       reinterpret_cast<LPVOID*>(&translations), &translationBytes) &&
        translations && translationBytes >= sizeof(LangCodePage)) {
        wchar_t subBlock[64] = {};
        swprintf_s(subBlock, L"\\StringFileInfo\\%04x%04x\\FileVersion",
                   translations[0].language, translations[0].codePage);

        wchar_t* text = nullptr;
        UINT     textChars = 0;
        if (VerQueryValueW(buffer.data(), subBlock,
                           reinterpret_cast<LPVOID*>(&text), &textChars) &&
            text && textChars > 1) {
            return text;
        }
    }

    VS_FIXEDFILEINFO* info = nullptr;
    UINT              infoBytes = 0;
    if (VerQueryValueW(buffer.data(), L"\\", reinterpret_cast<LPVOID*>(&info), &infoBytes) &&
        info && infoBytes >= sizeof(VS_FIXEDFILEINFO)) {
        wchar_t text[64] = {};
        swprintf_s(text, L"%u.%u.%u.%u",
                   HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                   HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
        return text;
    }
    return {};
}

} // namespace

DWORD FindProcessId(const std::wstring& exeName) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    DWORD pid = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exeName.c_str()) == 0) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

Process::~Process() {
    Detach();
}

bool Process::Attach(const std::wstring& exeName) {
    DWORD pid = FindProcessId(exeName);
    if (pid == 0) {
        SetError(L"proses tidak ditemukan");
        return false;
    }
    return AttachPid(pid);
}

bool Process::AttachPid(DWORD pid) {
    Detach();
    if (pid == 0) {
        SetError(L"PID kosong");
        return false;
    }

    constexpr DWORD access = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                             PROCESS_QUERY_INFORMATION;

    HANDLE handle = OpenProcess(access, FALSE, pid);
    if (!handle) {
        EnableDebugPrivilege();
        handle = OpenProcess(access, FALSE, pid);
    }
    if (!handle) {
        SetError(L"OpenProcess gagal (error " + std::to_wstring(GetLastError()) +
                 L") — jalankan sebagai Administrator");
        return false;
    }

    handle_ = handle;
    pid_    = pid;
    error_.clear();
    return true;
}

void Process::Detach() {
    if (handle_) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
    pid_ = 0;
}

bool Process::IsAlive() const {
    if (!handle_) return false;
    DWORD code = 0;
    if (!GetExitCodeProcess(handle_, &code)) return false;
    return code == STILL_ACTIVE;
}

ModuleInfo Process::MainModule() const {
    ModuleInfo info;
    if (!IsOpen()) return info;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid_);
    if (snapshot == INVALID_HANDLE_VALUE) return info;

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry)) {
        info.base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
        info.size = entry.modBaseSize;
        info.path = entry.szExePath;
    }
    CloseHandle(snapshot);
    return info;
}

std::wstring Process::ImagePath() const {
    if (pid_ == 0) return {};
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid_);
    if (!handle) return {};

    wchar_t buffer[MAX_PATH * 2] = {};
    DWORD   size = static_cast<DWORD>(std::size(buffer));
    std::wstring path;
    if (QueryFullProcessImageNameW(handle, 0, buffer, &size)) {
        path.assign(buffer, size);
    }
    CloseHandle(handle);
    return path;
}

std::wstring Process::Version() const {
    std::wstring path = ImagePath();
    if (path.empty()) {
        ModuleInfo info = MainModule();
        path = info.path;
    }
    if (path.empty()) return {};

    // Roblox stores the version as "0, 748, 0, 7481526"; normalise separators so
    // the value matches offsets.json keys.
    std::wstring raw = FileVersionString(path);
    std::wstring normalized;
    normalized.reserve(raw.size());
    for (wchar_t c : raw) {
        if (c == L',' || c == L' ' || c == L'\t') {
            if (!normalized.empty() && normalized.back() != L'.') normalized.push_back(L'.');
        } else {
            normalized.push_back(c);
        }
    }
    return normalized;
}

bool IsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    TOKEN_ELEVATION elevation{};
    DWORD           size = sizeof(elevation);
    bool            elevated = false;
    if (GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)) {
        elevated = elevation.TokenIsElevated != 0;
    }
    CloseHandle(token);
    return elevated;
}

bool EnableDebugPrivilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;

    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount           = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    if (!LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &privileges.Privileges[0].Luid)) {
        CloseHandle(token);
        return false;
    }

    bool ok = AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr) &&
              GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

std::string Utf8FromWide(const std::wstring& text) {
    if (text.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                   nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring WideFromUtf8(const std::string& text) {
    if (text.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                   nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), size);
    return out;
}

std::string Hex(uintptr_t value) {
    char buffer[32] = {};
    sprintf_s(buffer, "0x%llX", static_cast<unsigned long long>(value));
    return buffer;
}

} // namespace Rbx
