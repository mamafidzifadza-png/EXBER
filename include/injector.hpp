#pragma once
#include <Windows.h>
#include <TlHelp32.h>
#include <string>
#include <vector>
#include <filesystem>
#include <functional>
#include <cwchar>

namespace RbxExecutor {

    // ─────────────────────────────────────────────
    //  Injection method enum
    // ─────────────────────────────────────────────
    enum class InjectionMethod {
        LoadLibrary,        // Classic CreateRemoteThread + LoadLibraryA
        ManualMap,          // Manual PE mapping (bypasses LdrLoadDll hooks)
        ThreadHijack,       // Hijack existing thread RIP
        SetWindowsHookEx,   // SetWindowsHookEx injection
    };

    // ─────────────────────────────────────────────
    //  Injection result
    // ─────────────────────────────────────────────
    struct InjectResult {
        bool        success;
        DWORD       errorCode;
        std::string message;
        HMODULE     remoteBase;  // Remote module base (ManualMap only)
    };

    // ─────────────────────────────────────────────
    //  Injector config
    // ─────────────────────────────────────────────
    struct InjectorConfig {
        InjectionMethod method        = InjectionMethod::ManualMap;
        bool            eraseHeaders  = true;   // Erase PE headers post-inject
        bool            randomizeBase = true;   // ASLR randomized alloc
        bool            unlinkModule  = true;   // Unlink from PEB LDR list
        bool            callDllMain   = true;
        DWORD           timeout       = 5000;   // ms wait for DLL init
    };

    // ─────────────────────────────────────────────
    //  Process utilities
    // ─────────────────────────────────────────────
    class ProcessHelper {
    public:
        static DWORD        FindPID(const std::wstring& procName);
        static bool         IsProcess64Bit(HANDLE hProc);
        static HANDLE       OpenTarget(DWORD pid, DWORD access = PROCESS_ALL_ACCESS);
        static std::wstring GetProcessPath(DWORD pid);
        static bool         IsElevated();
        static bool         EnableDebugPrivilege();
    };

    // ─────────────────────────────────────────────
    //  Core injector class
    // ─────────────────────────────────────────────
    class Injector {
    public:
        explicit Injector(const InjectorConfig& cfg = {});
        ~Injector();

        // Primary inject entry point
        InjectResult Inject(DWORD pid, const std::filesystem::path& dllPath);
        InjectResult Inject(DWORD pid, const std::vector<BYTE>& dllBytes);  // in-memory

        // Wait for Roblox and auto-inject
        InjectResult WaitAndInject(const std::filesystem::path& dllPath,
                                   const std::wstring& procName = L"RobloxPlayerBeta.exe",
                                   DWORD pollMs = 500);

        // Status callback (progress reporting to UI)
        using StatusCallback = std::function<void(const std::string& msg)>;
        void SetStatusCallback(StatusCallback cb) { m_statusCb = cb; }

    private:
        InjectorConfig  m_cfg;
        StatusCallback  m_statusCb;

        // ── Injection backends ────────────────────
        InjectResult InjectLoadLibrary(HANDLE hProc, const std::filesystem::path& dllPath);
        InjectResult InjectManualMap  (HANDLE hProc, const std::vector<BYTE>& dllBytes);
        InjectResult InjectThreadHijack(HANDLE hProc, const std::vector<BYTE>& dllBytes);

        // ── PE helpers (manual map) ───────────────
        bool  MapSections    (HANDLE hProc, BYTE* localBase, BYTE* remoteBase, IMAGE_NT_HEADERS* pNT);
        bool  RelocateImage  (BYTE* localBase, BYTE* remoteBase, IMAGE_NT_HEADERS* pNT);
        bool  ResolveImports (HANDLE hProc, BYTE* localBase, IMAGE_NT_HEADERS* pNT);
        bool  PatchTLS       (HANDLE hProc, BYTE* localBase, BYTE* remoteBase, IMAGE_NT_HEADERS* pNT);
        bool  CallEntryPoint (HANDLE hProc, BYTE* remoteBase, IMAGE_NT_HEADERS* pNT);

        // ── Stealth helpers ───────────────────────
        bool  EraseHeaders   (HANDLE hProc, BYTE* remoteBase);
        bool  UnlinkFromPEB  (HANDLE hProc, HMODULE hMod);
        LPVOID AllocStealth  (HANDLE hProc, SIZE_T size);  // randomised alloc

        void Log(const std::string& msg);
    };

} // namespace RbxExecutor
