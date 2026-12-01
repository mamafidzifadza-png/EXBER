#pragma once
#include "offsets.hpp"
#include <functional>
#include <string>

// ─────────────────────────────────────────────────────────────────────────────
//  Luau VM Hooks
//
//  Layer ini:
//  1. Mendapatkan lua_State executor kita dari scheduler Roblox
//  2. Escalate identity ke level 8 (full capability, mirip CoreScript)
//  3. Hook task scheduler untuk eksekusi script di main Luau thread
//  4. Menyediakan API eksekusi yang aman (via pcall)
// ─────────────────────────────────────────────────────────────────────────────

namespace Luau {

// ── Luau value types ─────────────────────────────────────────────────────────
enum LuaType : int {
    LUA_TNONE          = -1,
    LUA_TNIL           = 0,
    LUA_TBOOLEAN       = 1,
    LUA_TLIGHTUSERDATA = 2,
    LUA_TNUMBER        = 3,
    LUA_TVECTOR        = 4,
    LUA_TSTRING        = 5,
    LUA_TTABLE         = 6,
    LUA_TFUNCTION      = 7,
    LUA_TUSERDATA      = 8,
    LUA_TTHREAD        = 9,
};

// ── Function typedefs (Roblox Luau calling convention) ───────────────────────
using fn_lua_State_new    = lua_State*(*)( void*(*)(void*,void*,size_t), void* );
using fn_lua_close        = void(*)(lua_State*);
using fn_lua_pcall        = int(*)(lua_State*, int, int, int);
using fn_lua_getfield     = void(*)(lua_State*, int, const char*);
using fn_lua_setfield     = void(*)(lua_State*, int, const char*);
using fn_lua_pushvalue    = void(*)(lua_State*, int);
using fn_lua_pushstring   = void(*)(lua_State*, const char*);
using fn_lua_pushnumber   = void(*)(lua_State*, double);
using fn_lua_pushboolean  = void(*)(lua_State*, int);
using fn_lua_pushnil      = void(*)(lua_State*);
using fn_lua_pushcclosure = void(*)(lua_State*, lua_CFunction, const char*, int);
using fn_lua_tolstring    = const char*(*)(lua_State*, int, size_t*);
using fn_lua_tonumber     = double(*)(lua_State*, int);
using fn_lua_toboolean    = int(*)(lua_State*, int);
using fn_lua_type         = int(*)(lua_State*, int);
using fn_lua_gettop       = int(*)(lua_State*);
using fn_lua_settop       = void(*)(lua_State*, int);
using fn_lua_rawgeti      = void(*)(lua_State*, int, int);
using fn_lua_rawseti      = void(*)(lua_State*, int, int);
using fn_lua_createtable  = void(*)(lua_State*, int, int);
using fn_lua_newthread    = lua_State*(*)(lua_State*);
using fn_lua_resume       = int(*)(lua_State*, lua_State*, int);
using fn_luaL_loadbuffer  = int(*)(lua_State*, const char*, size_t, const char*);
using fn_luaL_ref         = int(*)(lua_State*, int);
using fn_luaL_unref       = void(*)(lua_State*, int, int);

// ── Global function pointers (diisi dari g_offsets) ──────────────────────────
struct LuauFunctions {
    fn_lua_State_new    new_state;
    fn_lua_close        close;
    fn_lua_pcall        pcall;
    fn_lua_getfield     getfield;
    fn_lua_setfield     setfield;
    fn_lua_pushvalue    pushvalue;
    fn_lua_pushstring   pushstring;
    fn_lua_pushnumber   pushnumber;
    fn_lua_pushboolean  pushboolean;
    fn_lua_pushnil      pushnil;
    fn_lua_pushcclosure pushcclosure;
    fn_lua_tolstring    tolstring;
    fn_lua_tonumber     tonumber;
    fn_lua_toboolean    toboolean;
    fn_lua_type         type;
    fn_lua_gettop       gettop;
    fn_lua_settop       settop;
    fn_lua_rawgeti      rawgeti;
    fn_lua_rawseti      rawseti;
    fn_lua_createtable  createtable;
    fn_lua_newthread    newthread;
    fn_lua_resume       resume;
    fn_luaL_loadbuffer  loadbuffer;
    fn_luaL_ref         ref;
    fn_luaL_unref       unref;

    bool Init(const ScannedOffsets& off);

    // Every pointer Execute/RegisterAll touches must be present before use.
    bool CanExecute() const {
        return pcall && getfield && setfield && pushvalue && type && gettop &&
               settop && rawgeti && rawseti && createtable && pushcclosure &&
               tolstring && loadbuffer;
    }
    bool CanRegister() const { return pushcclosure && setfield; }
};

extern LuauFunctions g_lua;

// ── Convenience macros ────────────────────────────────────────────────────────
#define lua_pop(L, n)        g_lua.settop(L, -(n)-1)
#define lua_pushcfunction(L, fn, name) g_lua.pushcclosure(L, fn, name, 0)
#define lua_isnil(L, n)      (g_lua.type(L, n) == LUA_TNIL)
#define lua_isstring(L, n)   (g_lua.type(L, n) == LUA_TSTRING)
#define lua_isnumber(L, n)   (g_lua.type(L, n) == LUA_TNUMBER)
#define lua_isfunction(L, n) (g_lua.type(L, n) == LUA_TFUNCTION)
#define lua_istable(L, n)    (g_lua.type(L, n) == LUA_TTABLE)
#define LUA_GLOBALSINDEX     (-10002)
#define LUA_REGISTRYINDEX    (-10000)

// ─────────────────────────────────────────────────────────────────────────────
//  ExtraSpace — Roblox menyimpan metadata tambahan di sini
//  Diakses via (char*)L - sizeof(ExtraSpace)
// ─────────────────────────────────────────────────────────────────────────────
struct ExtraSpace {
    uintptr  scriptRef;     // ref ke ModuleScript yang menjalankan thread ini
    uint32_t identity;      // identity/capability level (0-8)
    uint32_t pad;
    uintptr  contextPtr;    // ScriptContext pointer
    // ... lebih banyak field Roblox internal
};

inline ExtraSpace* GetExtraSpace(lua_State* L) {
    return reinterpret_cast<ExtraSpace*>(
        reinterpret_cast<char*>(L) - sizeof(ExtraSpace));
}

// ─────────────────────────────────────────────────────────────────────────────
//  Identity escalation
//  Level 8 = CoreScript = akses penuh ke semua Roblox API
// ─────────────────────────────────────────────────────────────────────────────
inline void EscalateIdentity(lua_State* L, uint32_t level = 8) {
    if (auto* es = GetExtraSpace(L)) {
        es->identity = level;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Task Scheduler hook
//  Roblox pakai job system — kita perlu inject eksekusi ke job cycle
//  agar script berjalan di main Luau thread (bukan thread terpisah yg akan crash)
// ─────────────────────────────────────────────────────────────────────────────
class SchedulerHook {
public:
    // Inisialisasi hook ke Roblox task scheduler
    static bool Install();
    static void Uninstall();

    // Queue script untuk dieksekusi di next scheduler tick
    static void QueueScript(const std::string& luaCode);

    // Callback ketika scheduler tick (kita injeksi eksekusi di sini)
    static void OnSchedulerStep(void* scheduler);

private:
    static void*       s_originalStepFn;   // Original scheduler step function
    static lua_State*  s_execState;        // lua_State kita (spawned dari Roblox state)

    // Trampoline untuk hook
    static void __fastcall HookedStep(void* scheduler, void* jobs);

    // Ambil lua_State dari ScriptContext Roblox
    static lua_State* GetRobloxState();

    // Spawn thread kita dari Roblox state
    static lua_State* SpawnExecutorThread(lua_State* robloxState);
};

// ─────────────────────────────────────────────────────────────────────────────
//  Script execution engine
// ─────────────────────────────────────────────────────────────────────────────
struct ExecResult {
    bool        success;
    std::string output;   // print output / error message
};

class Executor {
public:
    static bool Init();
    static void Shutdown();

    // Eksekusi script Luau. Thread-safe — boleh dipanggil dari pipe thread.
    static ExecResult Execute(const std::string& script);

    // Callback untuk output print (dipanggil saat script print(...))
    using OutputCallback = std::function<void(const std::string&)>;
    static void SetOutputCallback(OutputCallback cb);

    static bool IsReady() { return s_ready; }
    static lua_State* State() { return s_L; }

private:
    friend class SchedulerHook;

    static lua_State*      s_L;        // Main executor lua_State
    static bool            s_ready;
    static OutputCallback  s_outputCb;

    // Hook print() agar output dikirim ke UI via pipe
    static int Hook_print(lua_State* L);
    static int Hook_warn(lua_State* L);

    // Compile + load Luau bytecode
    static bool LoadScript(lua_State* L, const std::string& source,
                            const std::string& chunkName = "@executor");
};

} // namespace Luau
