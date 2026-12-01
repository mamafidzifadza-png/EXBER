#include "rbx/memory.hpp"

namespace Rbx {

namespace {

using NtReadVirtualMemoryFn  = LONG(NTAPI*)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
using NtWriteVirtualMemoryFn = LONG(NTAPI*)(HANDLE, PVOID, const VOID*, SIZE_T, PSIZE_T);

struct NativeApi {
    NtReadVirtualMemoryFn  read  = nullptr;
    NtWriteVirtualMemoryFn write = nullptr;

    NativeApi() {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return;
        read  = reinterpret_cast<NtReadVirtualMemoryFn>(
            GetProcAddress(ntdll, "NtReadVirtualMemory"));
        write = reinterpret_cast<NtWriteVirtualMemoryFn>(
            GetProcAddress(ntdll, "NtWriteVirtualMemory"));
    }
};

const NativeApi& Nt() {
    static const NativeApi api;
    return api;
}

} // namespace

bool Memory::Read(uintptr_t address, void* out, size_t size) const {
    if (!process_ || !out || size == 0) return false;

    if (Nt().read) {
        SIZE_T read = 0;
        LONG status = Nt().read(process_, reinterpret_cast<PVOID>(address), out, size, &read);
        if (status >= 0 && read == size) return true;
    }

    SIZE_T viaWin32 = 0;
    return ReadProcessMemory(process_, reinterpret_cast<LPCVOID>(address), out, size,
                             &viaWin32) != FALSE && viaWin32 == size;
}

bool Memory::Write(uintptr_t address, const void* data, size_t size) const {
    if (!process_ || !data || size == 0) return false;

    if (Nt().write) {
        SIZE_T written = 0;
        LONG status = Nt().write(process_, reinterpret_cast<PVOID>(address), data, size,
                                 &written);
        if (status >= 0 && written == size) return true;
    }

    SIZE_T viaWin32 = 0;
    return WriteProcessMemory(process_, reinterpret_cast<LPVOID>(address), data, size,
                              &viaWin32) != FALSE && viaWin32 == size;
}

std::optional<std::string> Memory::ReadString(uintptr_t address, size_t maxLen) const {
    if (maxLen == 0) return std::nullopt;

    std::vector<char> buffer(maxLen, '\0');
    if (!Read(address, buffer.data(), buffer.size())) return std::nullopt;

    size_t length = 0;
    while (length < buffer.size() && buffer[length] != '\0') ++length;
    if (length == buffer.size()) return std::nullopt;   // not NUL terminated in range

    return std::string(buffer.data(), length);
}

uintptr_t Memory::Allocate(size_t size, DWORD protect) const {
    if (!process_ || size == 0) return 0;
    void* result = VirtualAllocEx(process_, nullptr, size, MEM_COMMIT | MEM_RESERVE, protect);
    return reinterpret_cast<uintptr_t>(result);
}

bool Memory::Free(uintptr_t address) const {
    if (!process_ || address == 0) return false;
    return VirtualFreeEx(process_, reinterpret_cast<LPVOID>(address), 0, MEM_RELEASE) != FALSE;
}

bool Memory::Protect(uintptr_t address, size_t size, DWORD newProtect,
                     DWORD* oldProtect) const {
    if (!process_ || address == 0 || size == 0) return false;
    DWORD previous = 0;
    if (!VirtualProtectEx(process_, reinterpret_cast<LPVOID>(address), size, newProtect,
                          &previous)) {
        return false;
    }
    if (oldProtect) *oldProtect = previous;
    return true;
}

} // namespace Rbx
