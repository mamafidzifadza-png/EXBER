#include "luau/vm_hooks.hpp"
#include <queue>
#include <mutex>
#include <sstream>

namespace Luau {

// ─────────────────────────────────────────────────────────────────────────────
//  Globals
// ─────────────────────────────────────────────────────────────────────────────
LuauFunctions   g_lua{};

void*      SchedulerHook::s_originalStepFn = nullptr;
lua_State* SchedulerHook::s_execState      = nullptr;

lua_State* Executor::s_L         = nullptr;
bool       Executor::s_ready     = false;
Executor::OutputCallback Executor::s_outputCb;

// ─────────────────────────────────────────────────────────────────────────────
//  LuauFunctions::Init — cast semua offset ke function pointer
// ─────────────────────────────────────────────────────────────────────────────
bool LuauFunctions::Init(const ScannedOffsets& off) {
    // Bind only what the scanner found; CanExecute() decides whether it is
    // enough to run a script.
#define BIND(member, offset) \
    if (off.offset) member = reinterpret_cast<decltype(member)>(off.offset)

    BIND(new_state,    lua_newstate);
    BIND(close,        lua_close);
    BIND(pcall,        lua_pcall);
    BIND(getfield,     lua_getfield);
    BIND(setfield,     lua_setfield);
    BIND(pushvalue,    lua_pushvalue);
    BIND(pushstring,   lua_pushstring);
    BIND(pushnumber,   lua_pushnumber);
    BIND(pushboolean,  lua_pushboolean);
    BIND(pushnil,      lua_pushnil);
    BIND(pushcclosure, lua_pushcclosure);
    BIND(tolstring,    lua_tolstring);
    BIND(tonumber,     lua_tonumber);
    BIND(toboolean,    lua_toboolean);
    BIND(type,         lua_type);
    BIND(gettop,       lua_gettop);
    BIND(settop,       lua_settop);
    BIND(rawgeti,      lua_rawgeti);
    BIND(rawseti,      lua_rawseti);
    BIND(createtable,  lua_createtable);
    BIND(newthread,    lua_newthread);
    BIND(resume,       lua_resume);
    BIND(loadbuffer,   luaL_loadbuffer);
    BIND(ref,          luaL_ref);
    BIND(unref,        luaL_unref);

#undef BIND

    return CanExecute();
}

// ─────────────────────────────────────────────────────────────────────────────
//  Script queue (thread-safe)
// ─────────────────────────────────────────────────────────────────────────────
static std::queue<std::string> s_scriptQueue;
static std::mutex              s_queueMtx;

void SchedulerHook::QueueScript(const std::string& code) {
    std::lock_guard<std::mutex> lock(s_queueMtx);
    s_scriptQueue.push(code);
}

// ─────────────────────────────────────────────────────────────────────────────
//  GetRobloxState — dapatkan lua_State dari ScriptContext Roblox
//
//  ScriptContext adalah Roblox instance yang menyimpan Luau state utama.
//  Kita traverse dari TaskScheduler → job list → ScriptContext → lua_State.
// ─────────────────────────────────────────────────────────────────────────────
lua_State* SchedulerHook::GetRobloxState() {
    if (!g_offsets.ScriptContext) return nullptr;

    // ScriptContext adalah pointer yang sudah kita scan
    auto* ctx = reinterpret_cast<void*>(g_offsets.ScriptContext);
    if (!ctx) return nullptr;

    // Offset ke lua_State di dalam ScriptContext
    // Roblox menyimpan state di offset yang bervariasi — scan terpisah diperlukan
    // Ini adalah contoh offset umum (harus di-update per versi Roblox):
    constexpr uintptr STATE_OFFSET = 0x148;

    lua_State* L = *reinterpret_cast<lua_State**>(
        reinterpret_cast<char*>(ctx) + STATE_OFFSET);

    return L;
}

// ─────────────────────────────────────────────────────────────────────────────
//  SpawnExecutorThread — buat lua_State baru sebagai child dari state Roblox
//  lalu escalate identity-nya ke level 8
// ─────────────────────────────────────────────────────────────────────────────
lua_State* SchedulerHook::SpawnExecutorThread(lua_State* robloxState) {
    if (!robloxState || !g_lua.newthread || !g_lua.ref) return nullptr;

    // Buat coroutine baru sebagai child state
    lua_State* execL = g_lua.newthread(robloxState);
    if (!execL) return nullptr;

    // Ref state agar tidak di-GC oleh Roblox
    g_lua.ref(robloxState, LUA_REGISTRYINDEX);

    // Escalate ke CoreScript level
    EscalateIdentity(execL, 8);

    return execL;
}

// ─────────────────────────────────────────────────────────────────────────────
//  HookedStep — dipanggil setiap kali scheduler Roblox beriterasi
//  Kita injeksi eksekusi script di sini untuk thread-safety
// ─────────────────────────────────────────────────────────────────────────────
void __fastcall SchedulerHook::HookedStep(void* scheduler, void* jobs) {
    // Jalankan fungsi original dulu
    using StepFn = void(__fastcall*)(void*, void*);
    if (s_originalStepFn)
        reinterpret_cast<StepFn>(s_originalStepFn)(scheduler, jobs);

    // Kalau belum punya executor state, coba dapatkan sekarang
    if (!s_execState) {
        lua_State* robloxL = GetRobloxState();
        if (robloxL) {
            s_execState = SpawnExecutorThread(robloxL);
            if (s_execState) {
                Executor::s_L    = s_execState;
                Executor::s_ready = g_lua.CanExecute();
            }
        }
        return;
    }

    // Ambil dan eksekusi semua script yang antri
    std::queue<std::string> pending;
    {
        std::lock_guard<std::mutex> lock(s_queueMtx);
        std::swap(pending, s_scriptQueue);
    }

    while (!pending.empty()) {
        std::string script = pending.front();
        pending.pop();
        Executor::Execute(script);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//  SchedulerHook::Install — hook vftable scheduler Roblox
//
//  Roblox TaskScheduler adalah class C++ dengan virtual functions.
//  Kita patch vftable pointer untuk intercept step/cycle function.
// ─────────────────────────────────────────────────────────────────────────────
bool SchedulerHook::Install() {
    if (!g_offsets.TaskScheduler) {
        // Fallback: polling thread jika scheduler tidak ditemukan
        // Dibuat sebagai thread terpisah yang polling GetRobloxState()
        CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
            while (true) {
                if (!s_execState) {
                    lua_State* robloxL = GetRobloxState();
                    if (robloxL) {
                        s_execState       = SpawnExecutorThread(robloxL);
                        Executor::s_L     = s_execState;
                        Executor::s_ready = s_execState && g_lua.CanExecute();
                    }
                }

                // Eksekusi script yang antri
                if (s_execState) {
                    std::queue<std::string> pending;
                    {
                        std::lock_guard<std::mutex> lock(s_queueMtx);
                        std::swap(pending, s_scriptQueue);
                    }
                    while (!pending.empty()) {
                        Executor::Execute(pending.front());
                        pending.pop();
                    }
                }
                Sleep(10);
            }
            return 0;
        }, nullptr, 0, nullptr);
        return true;
    }

    // vftable hook ke scheduler
    void*  scheduler = reinterpret_cast<void*>(g_offsets.TaskScheduler);
    void** vftable   = *reinterpret_cast<void***>(scheduler);

    // Index vftable untuk step function (biasanya 1 atau 2 — tergantung Roblox versi)
    constexpr int STEP_VFTABLE_IDX = 1;

    s_originalStepFn = vftable[STEP_VFTABLE_IDX];

    DWORD oldProt;
    VirtualProtect(&vftable[STEP_VFTABLE_IDX], sizeof(void*), PAGE_READWRITE, &oldProt);
    vftable[STEP_VFTABLE_IDX] = reinterpret_cast<void*>(HookedStep);
    VirtualProtect(&vftable[STEP_VFTABLE_IDX], sizeof(void*), oldProt, &oldProt);

    return true;
}

void SchedulerHook::Uninstall() {
    if (!s_originalStepFn || !g_offsets.TaskScheduler) return;

    void*  scheduler = reinterpret_cast<void*>(g_offsets.TaskScheduler);
    void** vftable   = *reinterpret_cast<void***>(scheduler);

    constexpr int STEP_VFTABLE_IDX = 1;
    DWORD oldProt;
    VirtualProtect(&vftable[STEP_VFTABLE_IDX], sizeof(void*), PAGE_READWRITE, &oldProt);
    vftable[STEP_VFTABLE_IDX] = s_originalStepFn;
    VirtualProtect(&vftable[STEP_VFTABLE_IDX], sizeof(void*), oldProt, &oldProt);

    s_originalStepFn = nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Executor::Hook_print — intercept print() agar output dikirim ke UI
// ─────────────────────────────────────────────────────────────────────────────
int Executor::Hook_print(lua_State* L) {
    if (!g_lua.tolstring) return 0;
    int n = g_lua.gettop(L);
    std::ostringstream oss;

    for (int i = 1; i <= n; i++) {
        if (i > 1) oss << "\t";
        size_t len = 0;
        const char* s = g_lua.tolstring(L, i, &len);
        if (s) oss.write(s, len);
        else   oss << "(nil)";
    }

    std::string out = oss.str();
    if (s_outputCb) s_outputCb(out);

    return 0;
}

int Executor::Hook_warn(lua_State* L) {
    if (!g_lua.tolstring) return 0;
    int n = g_lua.gettop(L);
    std::ostringstream oss;
    oss << "[warn] ";
    for (int i = 1; i <= n; i++) {
        if (i > 1) oss << " ";
        size_t len = 0;
        const char* s = g_lua.tolstring(L, i, &len);
        if (s) oss.write(s, len);
    }
    if (s_outputCb) s_outputCb(oss.str());
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Executor::Init — setup executor state, hook print/warn
// ─────────────────────────────────────────────────────────────────────────────
bool Executor::Init() {
    // State akan di-set oleh SchedulerHook saat Roblox siap
    // Kita hanya perlu install scheduler hook
    return SchedulerHook::Install();
}

void Executor::Shutdown() {
    SchedulerHook::Uninstall();
    s_L     = nullptr;
    s_ready = false;
}

void Executor::SetOutputCallback(OutputCallback cb) {
    s_outputCb = cb;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Executor::LoadScript — compile Luau source ke bytecode dan load ke state
//
//  Roblox menggunakan Luau compiler internal (bukan lua_load standar).
//  luaL_loadbuffer di Roblox binary menerima source dan mengcompile secara
//  otomatis dengan Luau compiler (bukan Lua 5.1 standard).
// ─────────────────────────────────────────────────────────────────────────────
bool Executor::LoadScript(lua_State* L, const std::string& source,
                           const std::string& chunkName) {
    if (!g_lua.loadbuffer) return false;

    int result = g_lua.loadbuffer(L,
                                   source.c_str(),
                                   source.size(),
                                   chunkName.c_str());
    return result == 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Executor::Execute — compile dan run script via pcall
// ─────────────────────────────────────────────────────────────────────────────
ExecResult Executor::Execute(const std::string& script) {
    if (!s_L || !s_ready)
        return { false, "Executor belum siap — tunggu inject selesai" };
    if (!g_lua.CanExecute())
        return { false, "Luau binding belum lengkap — offset scan parsial" };

    lua_State* L = s_L;
    int top = g_lua.gettop(L);

    // Override print/warn di global env dengan hook kita
    lua_pushcfunction(L, Hook_print, "print");
    g_lua.setfield(L, LUA_GLOBALSINDEX, "print");

    lua_pushcfunction(L, Hook_warn, "warn");
    g_lua.setfield(L, LUA_GLOBALSINDEX, "warn");

    // Load script
    if (!LoadScript(L, script)) {
        // Error compile — ambil pesan error dari stack
        ExecResult res{ false, "Compile error" };
        size_t len = 0;
        const char* err = g_lua.tolstring(L, -1, &len);
        if (err) res.output = std::string(err, len);
        g_lua.settop(L, top);
        return res;
    }

    // Jalankan via pcall (aman, tidak crash jika script error)
    int pcallResult = g_lua.pcall(L, 0, 0, 0);

    ExecResult res;
    if (pcallResult == 0) {
        res.success = true;
        res.output  = "OK";
    } else {
        res.success = false;
        size_t len = 0;
        const char* err = g_lua.tolstring(L, -1, &len);
        res.output = err ? std::string(err, len) : "Runtime error (no message)";
        if (s_outputCb) s_outputCb("[error] " + res.output);
    }

    g_lua.settop(L, top);
    return res;
}

} // namespace Luau
