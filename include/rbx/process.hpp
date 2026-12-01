#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>

// ─────────────────────────────────────────────────────────────────────────────
//  External process access — no injection, no DLL, no remote thread.
//
//  Everything the executor needs is read from / written to Roblox from this
//  process. This is the level-3 architecture: we never load code into Roblox,
//  so there is no module to enumerate and no thread to whitelist.
// ─────────────────────────────────────────────────────────────────────────────

namespace Rbx {

struct ModuleInfo {
    uintptr_t    base = 0;
    uint32_t     size = 0;
    std::wstring path;
};

class Process {
public:
    Process() = default;
    ~Process();

    Process(const Process&)            = delete;
    Process& operator=(const Process&) = delete;

    // Find RobloxPlayerBeta.exe and open it for memory access.
    bool Attach(const std::wstring& exeName = L"RobloxPlayerBeta.exe");
    bool AttachPid(DWORD pid);
    void Detach();

    bool   IsOpen() const { return handle_ != nullptr; }
    DWORD  Pid()    const { return pid_; }
    HANDLE Handle() const { return handle_; }

    bool        IsAlive() const;
    ModuleInfo  MainModule() const;
    std::wstring ImagePath() const;
    std::wstring Version() const;   // file version, e.g. "0.703.0.7030899"

    // Last failure, human readable.
    const std::wstring& LastError() const { return error_; }

private:
    HANDLE       handle_ = nullptr;
    DWORD        pid_    = 0;
    std::wstring error_;

    void SetError(const std::wstring& text) { error_ = text; }
};

DWORD        FindProcessId(const std::wstring& exeName);
bool         IsElevated();
bool         EnableDebugPrivilege();
std::string  Utf8FromWide(const std::wstring& text);
std::wstring WideFromUtf8(const std::string& text);
std::string  Hex(uintptr_t value);

} // namespace Rbx
