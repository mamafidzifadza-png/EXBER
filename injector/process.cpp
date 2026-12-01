#include "../include/injector.hpp"
#include <Psapi.h>
#include <shlobj.h>
#pragma comment(lib, "Psapi.lib")

namespace RbxExecutor {

// ─────────────────────────────────────────────────────────────────────────────
//  FindPID — scan semua proses, return PID pertama yang match nama
// ─────────────────────────────────────────────────────────────────────────────
DWORD ProcessHelper::FindPID(const std::wstring& procName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe{ .dwSize = sizeof(PROCESSENTRY32W) };
    DWORD pid = 0;

    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, procName.c_str()) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    return pid;
}

// ─────────────────────────────────────────────────────────────────────────────
//  IsProcess64Bit — cek apakah proses target 64-bit
// ─────────────────────────────────────────────────────────────────────────────
bool ProcessHelper::IsProcess64Bit(HANDLE hProc) {
    BOOL wow64 = FALSE;
    IsWow64Process(hProc, &wow64);
    // Jika berjalan di 64-bit OS dan BUKAN WoW64 → 64-bit native
    return !wow64;
}

// ─────────────────────────────────────────────────────────────────────────────
//  OpenTarget — buka handle ke proses target dengan access mask yang diminta
// ─────────────────────────────────────────────────────────────────────────────
HANDLE ProcessHelper::OpenTarget(DWORD pid, DWORD access) {
    HANDLE hProc = OpenProcess(access, FALSE, pid);
    if (!hProc) {
        // Coba dengan debug privilege
        EnableDebugPrivilege();
        hProc = OpenProcess(access, FALSE, pid);
    }
    return hProc;
}

// ─────────────────────────────────────────────────────────────────────────────
//  GetProcessPath — ambil path executable proses
// ─────────────────────────────────────────────────────────────────────────────
std::wstring ProcessHelper::GetProcessPath(DWORD pid) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};

    wchar_t buf[MAX_PATH]{};
    DWORD   size = MAX_PATH;
    QueryFullProcessImageNameW(hProc, 0, buf, &size);
    CloseHandle(hProc);
    return buf;
}

// ─────────────────────────────────────────────────────────────────────────────
//  IsElevated — cek apakah proses kita running sebagai Administrator
// ─────────────────────────────────────────────────────────────────────────────
bool ProcessHelper::IsElevated() {
    bool elevated = false;
    HANDLE token  = nullptr;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION elev{};
        DWORD sz = sizeof(elev);
        if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &sz))
            elevated = (elev.TokenIsElevated != 0);
        CloseHandle(token);
    }
    return elevated;
}

// ─────────────────────────────────────────────────────────────────────────────
//  EnableDebugPrivilege — aktifkan SeDebugPrivilege untuk bypass beberapa
//  proteksi akses proses
// ─────────────────────────────────────────────────────────────────────────────
bool ProcessHelper::EnableDebugPrivilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;

    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    if (!LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &tp.Privileges[0].Luid)) {
        CloseHandle(token);
        return false;
    }

    bool ok = AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr)
              && GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

} // namespace RbxExecutor
