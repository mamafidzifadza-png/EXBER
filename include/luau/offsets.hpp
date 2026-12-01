#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>
#include <optional>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
//  Luau VM Offsets
//
//  Semua offset ini di-scan secara runtime dari Roblox binary.
//  Roblox mengupdate client secara rutin, jadi JANGAN hardcode offset —
//  gunakan signature scanning (AOB scan) untuk robustness.
// ─────────────────────────────────────────────────────────────────────────────

namespace Luau {

// ── Tipe dasar Luau ───────────────────────────────────────────────────────────
struct lua_State;                       // forward decl
using lua_CFunction = int(*)(lua_State*);
using uintptr     = uintptr_t;

// ── lua_State layout (Luau 0.6xx — Roblox fork) ─────────────────────────────
// Roblox memakai fork internal Luau yang berbeda dari open-source.
// Field ini di-reverse dari binary Roblox.
struct RobloxLuaState {
    // --- header (sama dengan upstream) ---
    struct CallInfo* ci;        // +0x00 current call info
    struct CallInfo* base_ci;   // +0x08 base call info array
    struct TValue*   top;       // +0x10 stack top (next free slot)
    struct TValue*   base;      // +0x18 base of current frame
    struct TValue*   stack;     // +0x20 stack base
    struct TValue*   stack_end; // +0x28 end of stack

    // --- Roblox additions ---
    uint8_t          status;    // +0x30 thread status
    uint8_t          pad[7];
    lua_State*       gt;        // +0x38 global state (lua_State* dari main thread)
    struct global_State* l_G;   // +0x40 actual global_State

    // ... (lebih banyak field, tapi ini yang paling sering dipakai)
};

// ── Scanned offsets (diisi saat runtime) ─────────────────────────────────────
struct ScannedOffsets {
    // ── Task scheduler ────────────────────────────────────────────────────────
    uintptr TaskScheduler;          // GetTaskScheduler() result
    uintptr TaskScheduler_Jobs;     // offset ke job list di dalam TaskScheduler
    uintptr ScriptContext;          // ScriptContext instance di DataModel

    // ── Luau functions (dalam Roblox binary) ─────────────────────────────────
    uintptr luaO_nilobject;         // nil object constant
    uintptr luaD_throw;             // lua_error internal
    uintptr luaD_call;              // protected call internal
    uintptr lua_newstate;           // create new lua_State
    uintptr lua_close;
    uintptr lua_getfield;
    uintptr lua_setfield;
    uintptr lua_pushvalue;
    uintptr lua_pushstring;
    uintptr lua_pushnumber;
    uintptr lua_pushboolean;
    uintptr lua_pushnil;
    uintptr lua_pushcclosure;
    uintptr lua_pcall;
    uintptr lua_tolstring;
    uintptr lua_tonumber;
    uintptr lua_toboolean;
    uintptr lua_type;
    uintptr lua_rawgeti;
    uintptr lua_rawseti;
    uintptr lua_createtable;
    uintptr lua_settop;
    uintptr lua_gettop;
    uintptr lua_newuserdata;
    uintptr lua_newthread;
    uintptr lua_resume;
    uintptr lua_yield;
    uintptr luaL_newmetatable;
    uintptr luaL_loadbuffer;
    uintptr luaL_ref;
    uintptr luaL_unref;

    // ── Identity / capability ─────────────────────────────────────────────────
    uintptr ExtraSpace_identity;    // offset ExtraSpace.identity di lua_State
    uintptr ExtraSpace_scriptRef;   // offset ExtraSpace ke ModuleScript ref

    bool valid = false;
};

extern ScannedOffsets g_offsets;

// ─────────────────────────────────────────────────────────────────────────────
//  AOB (Array of Bytes) signature scanner
// ─────────────────────────────────────────────────────────────────────────────
class Scanner {
public:
    // Scan region memori untuk pattern dengan wildcard '?'
    // Contoh pattern: "48 8B 05 ? ? ? ? 48 85 C0"
    static uintptr ScanPattern(const char* pattern,
                                uintptr start = 0,
                                uintptr end   = 0);

    // Scan dari base module
    static uintptr ScanModule(const char* pattern,
                               const wchar_t* module = nullptr);

    // Resolve relative address (RIP-relative instruction)
    // Banyak Roblox pointer disimpan sebagai: lea rax, [rip+offset]
    static uintptr ResolveRIP(uintptr instrAddr, int offsetPos = 3, int instrLen = 7);

    // Scan dan langsung resolve RIP
    static uintptr ScanAndResolve(const char* pattern,
                                   int offsetPos = 3, int instrLen = 7);

private:
    static bool MatchPattern(const uint8_t* data, const uint8_t* pat,
                              const uint8_t* mask, size_t len);
    static void ParsePattern(const char* pattern,
                              std::vector<uint8_t>& bytes,
                              std::vector<uint8_t>& mask);
};

// ─────────────────────────────────────────────────────────────────────────────
//  Offset finder — kumpulkan semua offset via AOB scan
// ─────────────────────────────────────────────────────────────────────────────
class OffsetFinder {
public:
    // Jalankan semua scan. Return false jika ada offset kritikal yang gagal.
    static bool FindAll(ScannedOffsets& out);

private:
    // ── Signature patterns (update setiap Roblox update besar) ───────────────
    // Format: human-readable name, AOB pattern, offset adjustment, resolve RIP?

    static uintptr FindTaskScheduler();
    static uintptr FindScriptContext();
    static uintptr FindLuaNewState();
    static uintptr FindLuaPCall();
    static uintptr FindLuaGetField();
    static uintptr FindLuaSetField();
    static uintptr FindLuaPushValue();
    static uintptr FindLuaType();
    static uintptr FindIdentityOffset();
};

} // namespace Luau
