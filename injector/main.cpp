#include "../include/injector.hpp"
#include <iostream>
#include <string>
#include <filesystem>

// ─────────────────────────────────────────────────────────────────────────────
//  Roblox Executor — Injector Entry Point
//  
//  Usage:
//    injector.exe <payload.dll>           → inject ke Roblox yang sudah berjalan
//    injector.exe <payload.dll> --wait    → tunggu Roblox launch, lalu inject
//    injector.exe <payload.dll> --ll      → gunakan LoadLibrary (debug mode)
// ─────────────────────────────────────────────────────────────────────────────

int wmain(int argc, wchar_t* argv[]) {
    std::wcout << L"────────────────────────────────────────\n"
               << L"  RbxExecutor Injector v1.0\n"
               << L"  Manual Map | Thread Hijack | LL Mode\n"
               << L"────────────────────────────────────────\n\n";

    if (argc < 2) {
        std::wcerr << L"Usage: injector.exe <payload.dll> [--wait] [--ll]\n";
        return 1;
    }

    std::filesystem::path dllPath = argv[1];
    if (!std::filesystem::exists(dllPath)) {
        std::wcerr << L"[!] File tidak ditemukan: " << dllPath.wstring() << L"\n";
        return 1;
    }

    bool waitMode = false;
    bool llMode   = false;
    for (int i = 2; i < argc; i++) {
        if (std::wstring(argv[i]) == L"--wait") waitMode = true;
        if (std::wstring(argv[i]) == L"--ll")   llMode   = true;
    }

    // Cek elevation
    if (!RbxExecutor::ProcessHelper::IsElevated()) {
        std::wcout << L"[!] Tidak running sebagai Administrator — beberapa fitur mungkin gagal.\n";
    }

    // Setup injector
    RbxExecutor::InjectorConfig cfg;
    cfg.method        = llMode ? RbxExecutor::InjectionMethod::LoadLibrary
                                : RbxExecutor::InjectionMethod::ManualMap;
    cfg.eraseHeaders  = !llMode;
    cfg.randomizeBase = !llMode;
    cfg.unlinkModule  = !llMode;
    cfg.callDllMain   = true;
    cfg.timeout       = 8000;

    RbxExecutor::Injector injector(cfg);
    injector.SetStatusCallback([](const std::string& msg) {
        std::cout << msg << "\n";
    });

    std::cout << "[*] Mode: " << (llMode ? "LoadLibrary" : "Manual Map") << "\n";
    std::cout << "[*] DLL: " << dllPath.string() << "\n\n";

    RbxExecutor::InjectResult result;

    if (waitMode) {
        // Auto-inject ketika Roblox launch
        result = injector.WaitAndInject(dllPath, L"RobloxPlayerBeta.exe", 500);
    } else {
        // Inject ke Roblox yang sudah berjalan
        DWORD pid = RbxExecutor::ProcessHelper::FindPID(L"RobloxPlayerBeta.exe");
        if (pid == 0) {
            std::wcerr << L"[!] RobloxPlayerBeta.exe tidak ditemukan. Gunakan --wait untuk mode auto.\n";
            return 1;
        }
        std::cout << "[*] Roblox PID: " << pid << "\n";
        result = injector.Inject(pid, dllPath);
    }

    std::cout << "\n";
    if (result.success) {
        std::cout << "[+] INJECT BERHASIL\n";
        if (result.remoteBase)
            std::cout << "[+] Remote base: 0x" << std::hex << (ULONG_PTR)result.remoteBase << "\n";
    } else {
        std::cerr << "[-] INJECT GAGAL: " << result.message << "\n";
        std::cerr << "[-] Error code: 0x" << std::hex << result.errorCode << "\n";
        return 1;
    }

    return 0;
}
