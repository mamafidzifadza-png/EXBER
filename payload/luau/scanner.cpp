#include "luau/offsets.hpp"
#include <algorithm>
#include <vector>
#include <sstream>
#include <iomanip>
#include <Psapi.h>
#pragma comment(lib, "Psapi.lib")

namespace Luau {

ScannedOffsets g_offsets{};

// ─────────────────────────────────────────────────────────────────────────────
//  ParsePattern — convert string "48 8B ? ? 05" ke byte array + mask
// ─────────────────────────────────────────────────────────────────────────────
void Scanner::ParsePattern(const char* pattern,
                            std::vector<uint8_t>& bytes,
                            std::vector<uint8_t>& mask) {
    std::istringstream ss(pattern);
    std::string tok;
    while (ss >> tok) {
        if (tok == "?" || tok == "??") {
            bytes.push_back(0x00);
            mask.push_back(0);  // wildcard
        } else {
            bytes.push_back(static_cast<uint8_t>(std::stoul(tok, nullptr, 16)));
            mask.push_back(1);  // must match
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  MatchPattern — bandingkan data vs pattern dengan mask
// ─────────────────────────────────────────────────────────────────────────────
bool Scanner::MatchPattern(const uint8_t* data, const uint8_t* pat,
                            const uint8_t* mask, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (mask[i] && data[i] != pat[i]) return false;
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  ScanModule — scan seluruh .text section dari module yang diminta
// ─────────────────────────────────────────────────────────────────────────────
uintptr Scanner::ScanModule(const char* pattern, const wchar_t* module) {
    HMODULE hMod = module ? GetModuleHandleW(module) : GetModuleHandleW(nullptr);
    if (!hMod) return 0;

    // Ambil info module
    MODULEINFO mi{};
    if (!GetModuleInformation(GetCurrentProcess(), hMod, &mi, sizeof(mi)))
        return 0;

    return ScanPattern(pattern,
                       reinterpret_cast<uintptr>(mi.lpBaseOfDll),
                       reinterpret_cast<uintptr>(mi.lpBaseOfDll) + mi.SizeOfImage);
}

// ─────────────────────────────────────────────────────────────────────────────
//  ScanPattern — iterasi region memori dan cari pattern
// ─────────────────────────────────────────────────────────────────────────────
uintptr Scanner::ScanPattern(const char* pattern, uintptr start, uintptr end) {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask;
    ParsePattern(pattern, bytes, mask);

    if (bytes.empty()) return 0;
    size_t patLen = bytes.size();

    // Kalau tidak ada range, scan seluruh module utama
    if (start == 0 || end == 0) {
        HMODULE hMod = GetModuleHandleW(nullptr);
        MODULEINFO mi{};
        GetModuleInformation(GetCurrentProcess(), hMod, &mi, sizeof(mi));
        start = reinterpret_cast<uintptr>(mi.lpBaseOfDll);
        end   = start + mi.SizeOfImage;
    }

    // Scan page by page — skip page yang tidak readable
    MEMORY_BASIC_INFORMATION mbi{};
    uintptr addr = start;

    while (addr < end - patLen) {
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)))
            break;

        bool readable = (mbi.State == MEM_COMMIT) &&
                        !(mbi.Protect & PAGE_NOACCESS) &&
                        !(mbi.Protect & PAGE_GUARD);

        if (readable) {
            uintptr pageEnd = reinterpret_cast<uintptr>(mbi.BaseAddress)
                            + mbi.RegionSize;
            uintptr scanEnd = (std::min)(pageEnd, end) - patLen;

            for (uintptr cur = addr; cur <= scanEnd; cur++) {
                if (MatchPattern(reinterpret_cast<const uint8_t*>(cur),
                                 bytes.data(), mask.data(), patLen)) {
                    return cur;
                }
            }
        }

        addr = reinterpret_cast<uintptr>(mbi.BaseAddress) + mbi.RegionSize;
    }
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  ResolveRIP — baca relative offset dari instruksi dan hitung alamat absolut
//
//  Banyak referensi di Roblox berbentuk:
//    lea rax, [rip+offset]    → 48 8D 05 [4-byte offset]
//    call [rip+offset]        → FF 15 [4-byte offset]
//
//  Formula: absolute = instrAddr + offsetPos + 4 + *(int32*)(instrAddr+offsetPos)
// ─────────────────────────────────────────────────────────────────────────────
uintptr Scanner::ResolveRIP(uintptr instrAddr, int offsetPos, int instrLen) {
    if (!instrAddr) return 0;
    int32_t rel = *reinterpret_cast<int32_t*>(instrAddr + offsetPos);
    return instrAddr + instrLen + rel;
}

uintptr Scanner::ScanAndResolve(const char* pattern, int offsetPos, int instrLen) {
    uintptr addr = ScanModule(pattern);
    if (!addr) return 0;
    return ResolveRIP(addr, offsetPos, instrLen);
}

// ─────────────────────────────────────────────────────────────────────────────
//  OffsetFinder — scan semua offset yang dibutuhkan
//
//  CATATAN: Pattern AOB di bawah ini adalah CONTOH ILUSTRATIF.
//  Pattern nyata harus di-reverse dari Roblox binary terbaru.
//  Gunakan tools: x64dbg + Sig Maker plugin, atau IDA Pro.
// ─────────────────────────────────────────────────────────────────────────────

// TaskScheduler: biasanya diakses via singleton
// Pattern: cari GetTaskScheduler() atau referensi ke g_taskScheduler
uintptr OffsetFinder::FindTaskScheduler() {
    // Contoh pattern: mov rax, [rip+offset] ; test rax, rax ; jz ...
    // → lea rcx, [TaskScheduler singleton]
    uintptr addr = Scanner::ScanModule(
        "48 8B 05 ? ? ? ? 48 85 C0 74 ? 48 8B 40 ? C3");
    if (!addr) return 0;
    return Scanner::ResolveRIP(addr, 3, 7);
}

// lua_newstate — create new Luau state
uintptr OffsetFinder::FindLuaNewState() {
    // Pattern mencari prolog fungsi lua_newstate yang khas
    uintptr addr = Scanner::ScanModule(
        "48 89 5C 24 ? 48 89 74 24 ? 57 48 83 EC 20 49 8B F8 48 8B DA 48 8B F1");
    return addr;
}

// lua_pcall — protected call
uintptr OffsetFinder::FindLuaPCall() {
    uintptr addr = Scanner::ScanModule(
        "48 83 EC 28 45 33 C0 41 8D 50 01 E8 ? ? ? ? 48 83 C4 28 C3");
    return addr;
}

// lua_getfield
uintptr OffsetFinder::FindLuaGetField() {
    uintptr addr = Scanner::ScanModule(
        "48 89 5C 24 ? 55 56 57 48 83 EC 30 48 8B F9 8B EA");
    return addr;
}

// lua_setfield
uintptr OffsetFinder::FindLuaSetField() {
    uintptr addr = Scanner::ScanModule(
        "48 89 5C 24 ? 48 89 6C 24 ? 56 57 41 56 48 83 EC 30");
    return addr;
}

// lua_pushvalue
uintptr OffsetFinder::FindLuaPushValue() {
    uintptr addr = Scanner::ScanModule(
        "48 8B 41 10 48 8B 11 4C 8B C1 48 2B D1 48 C1 FA 04");
    return addr;
}

// lua_type
uintptr OffsetFinder::FindLuaType() {
    // lua_type sangat kecil, cari pattern yang khas
    uintptr addr = Scanner::ScanModule(
        "85 D2 78 ? 48 8B 41 18 48 8B 4C D0 ? 8B 41 08 C3");
    return addr;
}

// Identity offset — ExtraSpace di lua_State menyimpan identity level
// Roblox pakai ini untuk permission level (0-8, 8 = full capability)
uintptr OffsetFinder::FindIdentityOffset() {
    // Scan untuk referensi ke identity check dalam privilege escalation code
    uintptr addr = Scanner::ScanModule(
        "0F B6 81 ? ? ? ? 83 F8 06 77 ? 83 F8 03 73");
    if (!addr) return 0;
    // Offset ada di byte ke-3 dari instruksi movzx
    return *reinterpret_cast<uint32_t*>(addr + 3);
}

// ScriptContext — instance di dalam DataModel
uintptr OffsetFinder::FindScriptContext() {
    uintptr addr = Scanner::ScanModule(
        "48 8B 0D ? ? ? ? 48 85 C9 74 ? E8 ? ? ? ? 48 8B C8 E8 ? ? ? ? 48 85 C0");
    if (!addr) return 0;
    return Scanner::ResolveRIP(addr, 3, 7);
}

// ─────────────────────────────────────────────────────────────────────────────
//  FindAll — jalankan semua scanner
// ─────────────────────────────────────────────────────────────────────────────
bool OffsetFinder::FindAll(ScannedOffsets& out) {
    out = {};

    // ── Kritikal: harus berhasil ───────────────────────────────────────────
    out.lua_pcall     = FindLuaPCall();
    out.lua_getfield  = FindLuaGetField();
    out.lua_setfield  = FindLuaSetField();
    out.lua_pushvalue = FindLuaPushValue();
    out.lua_newstate  = FindLuaNewState();
    out.lua_type      = FindLuaType();

    bool critical_ok = out.lua_pcall && out.lua_getfield &&
                       out.lua_setfield && out.lua_type;

    // ── Opsional tapi penting ──────────────────────────────────────────────
    out.TaskScheduler       = FindTaskScheduler();
    out.ScriptContext        = FindScriptContext();
    out.ExtraSpace_identity  = FindIdentityOffset();

    out.valid = critical_ok;
    return critical_ok;
}

} // namespace Luau
