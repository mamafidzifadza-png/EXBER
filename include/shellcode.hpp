#pragma once
#include <Windows.h>

namespace RbxExecutor {

// ─────────────────────────────────────────────────────────────────────────────
//  Shellcode loader stub — dieksekusi di dalam proses Roblox via
//  CreateRemoteThread. Fungsi ini harus position-independent dan tidak boleh
//  referensi global/static apapun (tidak ada CRT, tidak ada IAT).
//
//  Alur kerja:
//    1. Resolve LoadLibraryA, GetProcAddress dari PEB InMemoryOrderModuleList
//    2. Load semua import DLL target
//    3. Panggil TLS callbacks (jika ada)
//    4. Panggil DllMain(hModule, DLL_PROCESS_ATTACH, NULL)
// ─────────────────────────────────────────────────────────────────────────────

#pragma pack(push, 1)
struct LoaderData {
    // ── Function pointers (diisi injector sebelum copy ke target) ────────────
    HMODULE  (WINAPI* fnLoadLibraryA)  (LPCSTR lpLibFileName);
    FARPROC  (WINAPI* fnGetProcAddress)(HMODULE hModule, LPCSTR lpProcName);
    LPVOID   (WINAPI* fnVirtualAlloc)  (LPVOID lpAddress, SIZE_T dwSize,
                                        DWORD flAllocationType, DWORD flProtect);
    BOOL     (WINAPI* fnVirtualFree)   (LPVOID lpAddress, SIZE_T dwSize,
                                        DWORD dwFreeType);
    void     (WINAPI* fnRtlZeroMemory) (PVOID Destination, SIZE_T Length);

    // ── DLL image ─────────────────────────────────────────────────────────────
    BYTE*  imageBase;    // remote base address dari DLL yang sudah dimapping
    DWORD  flags;        // bit 0 = callDllMain, bit 1 = callTLS

    // ── Status (ditulis stub, dibaca injector) ────────────────────────────────
    volatile DWORD status;  // 0 = pending, 1 = ok, 2 = fail
};
#pragma pack(pop)

// Status codes
constexpr DWORD LOADER_PENDING = 0;
constexpr DWORD LOADER_SUCCESS = 1;
constexpr DWORD LOADER_FAIL    = 2;

// ─────────────────────────────────────────────────────────────────────────────
//  Shellcode loader function — JANGAN tambahkan apapun di sini selain logika
//  PIC. Fungsi ini dikopy byte-for-byte ke proses target.
// ─────────────────────────────────────────────────────────────────────────────
inline DWORD WINAPI LoaderStub(LoaderData* pData) {
    if (!pData) return 1;

    auto* base = pData->imageBase;

    // ── Parse PE headers ─────────────────────────────────────────────────────
    auto* dosHdr = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* ntHdr  = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dosHdr->e_lfanew);
    auto* optHdr = &ntHdr->OptionalHeader;

    // ── Proses relokasi (delta dari preferred base) ──────────────────────────
    ULONG_PTR delta = reinterpret_cast<ULONG_PTR>(base) - optHdr->ImageBase;
    if (delta != 0) {
        auto* relocDir = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
            base + optHdr->DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress);

        while (relocDir->VirtualAddress) {
            DWORD  count  = (relocDir->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
            WORD*  relocs = reinterpret_cast<WORD*>(relocDir + 1);

            for (DWORD i = 0; i < count; i++) {
                if ((relocs[i] >> 12) == IMAGE_REL_BASED_DIR64) {
                    auto* patch = reinterpret_cast<ULONG_PTR*>(
                        base + relocDir->VirtualAddress + (relocs[i] & 0xFFF));
                    *patch += delta;
                }
            }
            relocDir = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
                reinterpret_cast<BYTE*>(relocDir) + relocDir->SizeOfBlock);
        }
    }

    // ── Resolve imports ───────────────────────────────────────────────────────
    auto* importDir = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        base + optHdr->DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);

    while (importDir->Name) {
        HMODULE hMod = pData->fnLoadLibraryA(
            reinterpret_cast<LPCSTR>(base + importDir->Name));

        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + importDir->OriginalFirstThunk);
        auto* iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + importDir->FirstThunk);

        while (origThunk->u1.AddressOfData) {
            if (origThunk->u1.Ordinal & IMAGE_ORDINAL_FLAG) {
                // Import by ordinal
                iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(
                    pData->fnGetProcAddress(hMod,
                        reinterpret_cast<LPCSTR>(origThunk->u1.Ordinal & 0xFFFF)));
            } else {
                // Import by name
                auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                    base + origThunk->u1.AddressOfData);
                iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(
                    pData->fnGetProcAddress(hMod, ibn->Name));
            }
            ++origThunk;
            ++iatThunk;
        }
        ++importDir;
    }

    // ── TLS Callbacks ─────────────────────────────────────────────────────────
    if ((pData->flags & 0x2) &&
        optHdr->DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].Size) {
        auto* tlsDir = reinterpret_cast<IMAGE_TLS_DIRECTORY*>(
            base + optHdr->DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress);
        auto** callbacks = reinterpret_cast<PIMAGE_TLS_CALLBACK*>(
            tlsDir->AddressOfCallBacks);
        if (callbacks) {
            while (*callbacks) {
                (*callbacks)(base, DLL_PROCESS_ATTACH, nullptr);
                ++callbacks;
            }
        }
    }

    // ── DllMain ───────────────────────────────────────────────────────────────
    if (pData->flags & 0x1) {
        using DllMainFn = BOOL(WINAPI*)(HMODULE, DWORD, LPVOID);
        auto* dllMain = reinterpret_cast<DllMainFn>(
            base + optHdr->AddressOfEntryPoint);
        if (!dllMain(reinterpret_cast<HMODULE>(base), DLL_PROCESS_ATTACH, nullptr)) {
            pData->status = LOADER_FAIL;
            return 1;
        }
    }

    pData->status = LOADER_SUCCESS;
    return 0;
}

// Sentinel untuk hitung ukuran shellcode
inline void LoaderStubEnd() {}

} // namespace RbxExecutor
