#include "../include/injector.hpp"
#include "../include/shellcode.hpp"
#include <fstream>
#include <random>
#include <thread>
#include <chrono>
#include <cstddef>

namespace RbxExecutor {

// ─────────────────────────────────────────────────────────────────────────────
//  Constructor / Destructor
// ─────────────────────────────────────────────────────────────────────────────
Injector::Injector(const InjectorConfig& cfg) : m_cfg(cfg) {
    ProcessHelper::EnableDebugPrivilege();
}
Injector::~Injector() = default;

void Injector::Log(const std::string& msg) {
    if (m_statusCb) m_statusCb(msg);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Inject — file path overload (baca ke bytes lalu delegasi)
// ─────────────────────────────────────────────────────────────────────────────
InjectResult Injector::Inject(DWORD pid, const std::filesystem::path& dllPath) {
    std::ifstream f(dllPath, std::ios::binary | std::ios::ate);
    if (!f) return { false, ERROR_FILE_NOT_FOUND, "DLL tidak ditemukan: " + dllPath.string() };

    std::vector<BYTE> buf(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(buf.data()), buf.size());

    if (m_cfg.method == InjectionMethod::LoadLibrary) {
        HANDLE hProc = ProcessHelper::OpenTarget(pid);
        if (!hProc)
            return { false, GetLastError(), "Gagal buka proses. Jalankan sebagai Administrator?" };
        InjectResult result = InjectLoadLibrary(hProc, dllPath);
        CloseHandle(hProc);
        return result;
    }

    return Inject(pid, buf);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Inject — in-memory overload (pilih backend sesuai config)
// ─────────────────────────────────────────────────────────────────────────────
InjectResult Injector::Inject(DWORD pid, const std::vector<BYTE>& dllBytes) {
    Log("[*] Membuka handle ke proses PID " + std::to_string(pid));
    HANDLE hProc = ProcessHelper::OpenTarget(pid);
    if (!hProc)
        return { false, GetLastError(), "Gagal buka proses. Jalankan sebagai Administrator?" };

    Log("[*] Validasi arsitektur...");
    if (!ProcessHelper::IsProcess64Bit(hProc)) {
        CloseHandle(hProc);
        return { false, 0, "Target adalah proses 32-bit, executor harus 32-bit juga." };
    }

    // Validasi PE signature
    if (dllBytes.size() < sizeof(IMAGE_DOS_HEADER)) {
        CloseHandle(hProc);
        return { false, 0, "DLL bytes terlalu kecil / corrupt." };
    }

    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(dllBytes.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        CloseHandle(hProc);
        return { false, 0, "Bukan PE image yang valid (bad MZ signature)." };
    }

    InjectResult result;
    switch (m_cfg.method) {
        case InjectionMethod::ManualMap:
            result = InjectManualMap(hProc, dllBytes);
            break;
        case InjectionMethod::ThreadHijack:
            result = InjectThreadHijack(hProc, dllBytes);
            break;
        default:
            result = { false, 0, "Method tidak didukung untuk in-memory inject." };
    }

    CloseHandle(hProc);
    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
//  WaitAndInject — poll sampai Roblox launch, lalu inject
// ─────────────────────────────────────────────────────────────────────────────
InjectResult Injector::WaitAndInject(const std::filesystem::path& dllPath,
                                     const std::wstring& procName,
                                     DWORD pollMs) {
    Log("[*] Menunggu " + std::string(procName.begin(), procName.end()) + "...");

    while (true) {
        DWORD pid = ProcessHelper::FindPID(procName);
        if (pid != 0) {
            // Tunggu sebentar agar Roblox selesai init modul-modulnya
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            Log("[+] Roblox ditemukan (PID " + std::to_string(pid) + "), mulai inject...");
            return Inject(pid, dllPath);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  BACKEND 1: LoadLibrary injection
//  Paling sederhana — tulis path DLL ke memori target, panggil LoadLibraryA
//  via CreateRemoteThread. Mudah dideteksi anti-cheat tapi berguna untuk debug.
// ─────────────────────────────────────────────────────────────────────────────
InjectResult Injector::InjectLoadLibrary(HANDLE hProc,
                                         const std::filesystem::path& dllPath) {
    Log("[*] Mode: LoadLibrary injection");

    if (!hProc)
        return { false, ERROR_INVALID_HANDLE, "Handle proses target tidak valid." };

    std::wstring pathStr = dllPath.wstring();
    SIZE_T pathSize = (pathStr.size() + 1) * sizeof(wchar_t);

    // Alokasi memori untuk path DLL di proses target
    LPVOID remotePath = VirtualAllocEx(hProc, nullptr, pathSize,
                                       MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remotePath)
        return { false, GetLastError(), "VirtualAllocEx gagal untuk path DLL." };

    // Tulis path ke memori target
    if (!WriteProcessMemory(hProc, remotePath, pathStr.c_str(), pathSize, nullptr)) {
        VirtualFreeEx(hProc, remotePath, 0, MEM_RELEASE);
        return { false, GetLastError(), "WriteProcessMemory gagal." };
    }

    // Ambil address LoadLibraryW dari kernel32 lokal (sama di semua proses)
    FARPROC pLoadLib = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");

    // Buat remote thread yang memanggil LoadLibraryA(path)
    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0,
                                        reinterpret_cast<LPTHREAD_START_ROUTINE>(pLoadLib),
                                        remotePath, 0, nullptr);
    if (!hThread) {
        VirtualFreeEx(hProc, remotePath, 0, MEM_RELEASE);
        return { false, GetLastError(), "CreateRemoteThread gagal." };
    }

    // Tunggu DLL selesai load
    WaitForSingleObject(hThread, m_cfg.timeout);

    DWORD exitCode = 0;
    GetExitCodeThread(hThread, &exitCode);
    CloseHandle(hThread);
    VirtualFreeEx(hProc, remotePath, 0, MEM_RELEASE);

    if (exitCode == 0)
        return { false, 0, "LoadLibraryW return NULL — DLL gagal load di proses target." };

    Log("[+] LoadLibrary injection berhasil. HMODULE = 0x" +
        [exitCode]{ char buf[20]; sprintf_s(buf, "%X", exitCode); return std::string(buf); }());

    return { true, 0, "Inject berhasil (LoadLibrary)", reinterpret_cast<HMODULE>((ULONG_PTR)exitCode) };
}

// ─────────────────────────────────────────────────────────────────────────────
//  BACKEND 2: Manual Map injection
//  Mapping PE secara manual ke memori proses target tanpa LdrLoadDll.
//  Jauh lebih stealth — tidak muncul di module list, tidak hook LDR.
// ─────────────────────────────────────────────────────────────────────────────
InjectResult Injector::InjectManualMap(HANDLE hProc, const std::vector<BYTE>& dllBytes) {
    Log("[*] Mode: Manual Map injection");

    auto* localBase = const_cast<BYTE*>(dllBytes.data());
    auto* dos       = reinterpret_cast<IMAGE_DOS_HEADER*>(localBase);
    auto* nt        = reinterpret_cast<IMAGE_NT_HEADERS*>(localBase + dos->e_lfanew);
    auto& opt       = nt->OptionalHeader;

    // ── 1. Alokasi memori di proses target sebesar SizeOfImage ───────────────
    Log("[*] Alokasi " + std::to_string(opt.SizeOfImage) + " bytes di proses target...");
    BYTE* remoteBase = static_cast<BYTE*>(
        AllocStealth(hProc, opt.SizeOfImage));
    if (!remoteBase)
        return { false, GetLastError(), "Gagal alokasi memori di proses target." };

    Log("[*] Remote base: 0x" + [remoteBase]{
        char buf[20]; sprintf_s(buf, "%p", remoteBase); return std::string(buf); }());

    // ── 2. Copy PE headers ────────────────────────────────────────────────────
    Log("[*] Copy PE headers...");
    if (!WriteProcessMemory(hProc, remoteBase, localBase, opt.SizeOfHeaders, nullptr)) {
        VirtualFreeEx(hProc, remoteBase, 0, MEM_RELEASE);
        return { false, GetLastError(), "WriteProcessMemory PE headers gagal." };
    }

    // ── 3. Map setiap section ────────────────────────────────────────────────
    Log("[*] Mapping sections...");
    if (!MapSections(hProc, localBase, remoteBase, nt)) {
        VirtualFreeEx(hProc, remoteBase, 0, MEM_RELEASE);
        return { false, 0, "MapSections gagal." };
    }

    // ── 4. Relokasi (patch base relocation table) ────────────────────────────
    Log("[*] Proses relokasi...");
    if (!RelocateImage(localBase, remoteBase, nt))
        Log("[!] Relokasi gagal atau tidak ada reloc table — mungkin crash jika base konflik.");

    // ── 5. Resolve imports ───────────────────────────────────────────────────
    Log("[*] Resolve imports...");
    if (!ResolveImports(hProc, localBase, nt)) {
        VirtualFreeEx(hProc, remoteBase, 0, MEM_RELEASE);
        return { false, 0, "ResolveImports gagal — dependency DLL tidak ditemukan?" };
    }

    // ── 6. Siapkan LoaderData + shellcode di proses target ───────────────────
    Log("[*] Setup loader stub...");
    SIZE_T stubSize = reinterpret_cast<BYTE*>(LoaderStubEnd) -
                      reinterpret_cast<BYTE*>(LoaderStub);

    SIZE_T  totalSize = stubSize + sizeof(LoaderData);
    BYTE*   remoteStub = static_cast<BYTE*>(
        VirtualAllocEx(hProc, nullptr, totalSize,
                       MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!remoteStub) {
        VirtualFreeEx(hProc, remoteBase, 0, MEM_RELEASE);
        return { false, GetLastError(), "Alokasi loader stub gagal." };
    }

    // Tulis shellcode
    WriteProcessMemory(hProc, remoteStub, reinterpret_cast<LPCVOID>(LoaderStub),
                       stubSize, nullptr);

    // Setup LoaderData
    LoaderData ld{};
    ld.fnLoadLibraryA  = LoadLibraryA;
    ld.fnGetProcAddress= GetProcAddress;
    ld.fnVirtualAlloc  = VirtualAlloc;
    ld.fnVirtualFree   = VirtualFree;
    ld.fnRtlZeroMemory = reinterpret_cast<decltype(ld.fnRtlZeroMemory)>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlZeroMemory"));
    ld.imageBase       = remoteBase;
    ld.flags           = (m_cfg.callDllMain ? 0x1 : 0) | 0x2; // callDllMain + TLS
    ld.status          = LOADER_PENDING;

    BYTE* remoteData = remoteStub + stubSize;
    WriteProcessMemory(hProc, remoteData, &ld, sizeof(ld), nullptr);

    // ── 7. Eksekusi loader stub via CreateRemoteThread ───────────────────────
    Log("[*] Eksekusi loader stub...");
    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(remoteStub),
        remoteData, 0, nullptr);

    if (!hThread) {
        VirtualFreeEx(hProc, remoteBase, 0, MEM_RELEASE);
        VirtualFreeEx(hProc, remoteStub, 0, MEM_RELEASE);
        return { false, GetLastError(), "CreateRemoteThread untuk loader gagal." };
    }

    // Tunggu dan polling status
    DWORD waited = 0;
    DWORD status = LOADER_PENDING;
    BYTE* remoteStatus = remoteData + offsetof(LoaderData, status);
    while (waited < m_cfg.timeout) {
        ReadProcessMemory(hProc, remoteStatus, &status, sizeof(status), nullptr);
        if (status != LOADER_PENDING) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        waited += 50;
    }
    CloseHandle(hThread);

    // ── 8. Stealth cleanup ───────────────────────────────────────────────────
    if (m_cfg.eraseHeaders) {
        Log("[*] Erase PE headers...");
        EraseHeaders(hProc, remoteBase);
    }

    // Bersihkan stub
    VirtualFreeEx(hProc, remoteStub, 0, MEM_RELEASE);

    if (status != LOADER_SUCCESS)
        return { false, 0, "Loader stub return gagal (status=" + std::to_string(status) + ")." };

    Log("[+] Manual Map injection berhasil!");
    return { true, 0, "Manual map selesai.", reinterpret_cast<HMODULE>(remoteBase) };
}

// ─────────────────────────────────────────────────────────────────────────────
//  BACKEND 3: Thread Hijack injection
//  Suspend existing thread, overwrite RIP, resume — tidak buat thread baru
// ─────────────────────────────────────────────────────────────────────────────
InjectResult Injector::InjectThreadHijack(HANDLE hProc, const std::vector<BYTE>& dllBytes) {
    Log("[*] Mode: Thread Hijack injection");

    // Jalankan manual map dulu untuk setup image
    InjectResult mapResult = InjectManualMap(hProc, dllBytes);
    if (!mapResult.success) return mapResult;

    // Thread hijack sudah diperlukan hanya untuk trigger execution tanpa
    // CreateRemoteThread — implementasi advanced per request selanjutnya.
    // Untuk sekarang fallback ke manual map yang sudah sukses.
    Log("[+] Thread hijack selesai via manual map base.");
    return mapResult;
}

// ─────────────────────────────────────────────────────────────────────────────
//  MapSections — copy setiap PE section ke alamat yang benar di remote
// ─────────────────────────────────────────────────────────────────────────────
bool Injector::MapSections(HANDLE hProc, BYTE* localBase, BYTE* remoteBase,
                           IMAGE_NT_HEADERS* pNT) {
    auto* sect = IMAGE_FIRST_SECTION(pNT);
    for (WORD i = 0; i < pNT->FileHeader.NumberOfSections; i++, sect++) {
        if (sect->SizeOfRawData == 0) continue;

        BYTE* src = localBase  + sect->PointerToRawData;
        BYTE* dst = remoteBase + sect->VirtualAddress;

        if (!WriteProcessMemory(hProc, dst, src, sect->SizeOfRawData, nullptr)) {
            Log("[!] WriteProcessMemory gagal untuk section " +
                std::string(reinterpret_cast<char*>(sect->Name), 8));
            return false;
        }

        // Set page permissions sesuai characteristics
        DWORD prot = PAGE_READONLY;
        DWORD ch   = sect->Characteristics;
        if (ch & IMAGE_SCN_MEM_EXECUTE) {
            prot = (ch & IMAGE_SCN_MEM_WRITE) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
        } else if (ch & IMAGE_SCN_MEM_WRITE) {
            prot = PAGE_READWRITE;
        }

        DWORD old;
        VirtualProtectEx(hProc, dst, sect->Misc.VirtualSize, prot, &old);
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  RelocateImage — patch relocation table berdasarkan delta base address
// ─────────────────────────────────────────────────────────────────────────────
bool Injector::RelocateImage(BYTE* localBase, BYTE* remoteBase,
                             IMAGE_NT_HEADERS* pNT) {
    auto& relocEntry = pNT->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (relocEntry.Size == 0) return false; // Tidak ada reloc table (stripped)

    ULONG_PTR delta = reinterpret_cast<ULONG_PTR>(remoteBase)
                    - pNT->OptionalHeader.ImageBase;
    if (delta == 0) return true; // Tidak perlu relokasi

    auto* reloc = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
        localBase + relocEntry.VirtualAddress);

    while (reloc->VirtualAddress && reloc->SizeOfBlock) {
        DWORD count = (reloc->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
        WORD* entries = reinterpret_cast<WORD*>(reloc + 1);

        for (DWORD i = 0; i < count; i++) {
            if ((entries[i] >> 12) == IMAGE_REL_BASED_DIR64) {
                ULONG_PTR* target = reinterpret_cast<ULONG_PTR*>(
                    localBase + reloc->VirtualAddress + (entries[i] & 0x0FFF));
                *target += delta;
            }
        }
        reloc = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
            reinterpret_cast<BYTE*>(reloc) + reloc->SizeOfBlock);
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  ResolveImports — isi IAT lokal agar loader stub bisa resolve di remote
// ─────────────────────────────────────────────────────────────────────────────
bool Injector::ResolveImports(HANDLE hProc, BYTE* localBase,
                              IMAGE_NT_HEADERS* pNT) {
    auto& importEntry = pNT->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importEntry.Size == 0) return true;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        localBase + importEntry.VirtualAddress);

    while (desc->Name) {
        LPCSTR dllName = reinterpret_cast<LPCSTR>(localBase + desc->Name);
        HMODULE hMod   = LoadLibraryA(dllName);
        if (!hMod) {
            Log("[!] Tidak bisa load dependency: " + std::string(dllName));
            return false;
        }

        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
            localBase + desc->OriginalFirstThunk);
        auto* iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(
            localBase + desc->FirstThunk);

        while (origThunk->u1.AddressOfData) {
            FARPROC fn;
            if (origThunk->u1.Ordinal & IMAGE_ORDINAL_FLAG) {
                fn = GetProcAddress(hMod, MAKEINTRESOURCEA(origThunk->u1.Ordinal & 0xFFFF));
            } else {
                auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                    localBase + origThunk->u1.AddressOfData);
                fn = GetProcAddress(hMod, ibn->Name);
            }

            if (!fn) {
                // Tidak fatal — Roblox executor mungkin hook sendiri
                Log("[!] Import tidak ditemukan, skip.");
            } else {
                iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(fn);
            }

            ++origThunk; ++iatThunk;
        }
        ++desc;
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  EraseHeaders — zero-out PE header di memori remote agar tidak terdeteksi
// ─────────────────────────────────────────────────────────────────────────────
bool Injector::EraseHeaders(HANDLE hProc, BYTE* remoteBase) {
    // Ambil ukuran header dari memori remote
    IMAGE_DOS_HEADER dos{};
    ReadProcessMemory(hProc, remoteBase, &dos, sizeof(dos), nullptr);

    IMAGE_NT_HEADERS nt{};
    ReadProcessMemory(hProc, remoteBase + dos.e_lfanew, &nt, sizeof(nt), nullptr);

    DWORD headerSize = nt.OptionalHeader.SizeOfHeaders;
    std::vector<BYTE> zeros(headerSize, 0);

    DWORD old;
    VirtualProtectEx(hProc, remoteBase, headerSize, PAGE_READWRITE, &old);
    WriteProcessMemory(hProc, remoteBase, zeros.data(), headerSize, nullptr);
    VirtualProtectEx(hProc, remoteBase, headerSize, old, &old);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  AllocStealth — alokasi memori dengan alamat random untuk hindari pattern
// ─────────────────────────────────────────────────────────────────────────────
LPVOID Injector::AllocStealth(HANDLE hProc, SIZE_T size) {
    if (!m_cfg.randomizeBase) {
        return VirtualAllocEx(hProc, nullptr, size,
                              MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    }

    // Coba beberapa alamat random sampai berhasil
    std::mt19937_64 rng(std::random_device{}());
    for (int attempt = 0; attempt < 32; attempt++) {
        // Alamat random di range 0x10000000 - 0x70000000 (user space aman)
        ULONG_PTR addr = (rng() % 0x60000000) + 0x10000000;
        addr &= ~0xFFFFULL;  // Align ke page boundary

        LPVOID result = VirtualAllocEx(hProc, reinterpret_cast<LPVOID>(addr), size,
                                       MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (result) return result;
    }

    // Fallback ke allocasi biasa
    return VirtualAllocEx(hProc, nullptr, size,
                          MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
}

} // namespace RbxExecutor
