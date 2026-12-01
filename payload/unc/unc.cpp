#include "unc/unc.hpp"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <array>
#include <stdexcept>
#include <Windows.h>
#include <wininet.h>
#pragma comment(lib, "wininet.lib")

namespace fs = std::filesystem;

// Definitions below are qualified (UNC::Env::...) and sit at global scope, so
// the Luau names must be visible here too, not only inside namespace UNC.
using namespace Luau;

// ─────────────────────────────────────────────────────────────────────────────
//  Luau internal structs kita perlu akses untuk UNC
// ─────────────────────────────────────────────────────────────────────────────

// RawTValue — Luau value as laid out in memory (16 bytes)
struct RawTValue {
    union {
        double   n;
        int64_t  b;
        void*    gc;
        void*    p;
    } value;
    int tt;   // type tag
    int extra;
};

// TString — Luau string header
struct TString {
    // GC header...
    uint8_t  tt;
    uint8_t  marked;
    uint8_t  extra;
    uint32_t hash;
    size_t   len;
    // string data follows immediately after in memory
};

// Proto — function prototype (bytecode)
struct Proto {
    // GC header
    uint8_t  tt;
    uint8_t  marked;
    uint8_t  nups;    // number of upvalues
    uint8_t  numparams;
    uint8_t  is_vararg;
    uint8_t  maxstacksize;
    int      sizecode;
    int      sizek;    // number of constants
    int      sizep;    // number of inner protos
    int      sizeupvalues;
    int      sizelineinfo;
    int      sizelocvars;
    RawTValue*  k;        // constants array
    uint32_t* code;    // bytecode
    Proto**  p;        // inner protos
    // ... more fields
};

// Closure — Luau closure
struct LClosure {
    uint8_t  tt;
    uint8_t  marked;
    uint8_t  isC;     // 0 = Lua closure, 1 = C closure
    uint8_t  nupvalues;
    // For Lua closures: Proto* follows
    Proto*   l_proto; // at offset varies — scan per version
    // TUpVal* upvals[]
};

// ─────────────────────────────────────────────────────────────────────────────
//  Executor workspace path
// ─────────────────────────────────────────────────────────────────────────────
static fs::path GetWorkspacePath() {
    char buf[MAX_PATH];
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    fs::path exePath(buf);
    fs::path ws = exePath.parent_path() / "workspace";
    if (!fs::exists(ws)) fs::create_directories(ws);
    return ws;
}

static fs::path SafePath(const std::string& rel) {
    fs::path ws = GetWorkspacePath();
    fs::path full = fs::weakly_canonical(ws / rel);
    // Path traversal guard — pastikan path ada di dalam workspace
    auto wsStr   = ws.string();
    auto fullStr = full.string();
    if (fullStr.rfind(wsStr, 0) != 0)
        throw std::runtime_error("Path traversal tidak diizinkan");
    return full;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Luau type helpers
// ─────────────────────────────────────────────────────────────────────────────
static bool IsLClosure(lua_State* L, int idx) {
    if (g_lua.type(L, idx) != Luau::LUA_TFUNCTION) return false;
    auto* cl = reinterpret_cast<LClosure*>(
        reinterpret_cast<RawTValue*>(/* stack[idx] */ nullptr)); // placeholder
    (void)cl;
    return true; // simplified — real impl reads isC field
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 1: Environment
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Env::getgenv(lua_State* L) {
    // Global env executor kita — table tersimpan di registry
    g_lua.rawgeti(L, LUA_REGISTRYINDEX, /* GENV_REF */ 1);
    return 1;
}

int UNC::Env::getrenv(lua_State* L) {
    // Global env Roblox: push _G dari state Roblox
    g_lua.getfield(L, LUA_GLOBALSINDEX, "_G");
    return 1;
}

int UNC::Env::getmenv(lua_State* L) {
    // getmenv(fn) — env dari function tertentu
    // Luau tidak punya per-function env (tidak seperti Lua 5.1)
    // Return global env sebagai fallback standard
    g_lua.getfield(L, LUA_GLOBALSINDEX, "_G");
    return 1;
}

int UNC::Env::getsenv(lua_State* L) {
    // getsenv(script) — env dari LocalScript/ModuleScript
    // Roblox menyimpan script env di getgenv() mereka sendiri
    // Implementasi nyata: traverse loaded scripts dan ambil env-nya
    if (g_lua.type(L, 1) != Luau::LUA_TUSERDATA) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "argument #1 harus Instance (Script)");
        return 2;
    }
    // Placeholder — implementasi lengkap memerlukan ScriptContext traversal
    g_lua.getfield(L, LUA_GLOBALSINDEX, "_G");
    return 1;
}

int UNC::Env::getfenv(lua_State* L) {
    g_lua.getfield(L, LUA_GLOBALSINDEX, "_G");
    return 1;
}

int UNC::Env::setfenv(lua_State* L) {
    // setfenv tidak fully supported di Luau — log warning
    return 0;
}

int UNC::Env::getloadedmodules(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    // Implementasi: iterate require cache di Roblox
    return 1;
}

int UNC::Env::getrequire(lua_State* L) {
    g_lua.pushnil(L);
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 2: Closure
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Closure::iscclosure(lua_State* L) {
    if (g_lua.type(L, 1) != Luau::LUA_TFUNCTION) {
        g_lua.pushboolean(L, 0);
        return 1;
    }
    // Baca isC field dari closure
    // Offset ke isC: 0x02 dari GC header
    void* fn = nullptr; // = lua_topointer(L, 1)
    // real impl: auto* cl = (LClosure*)fn; pushboolean(L, cl->isC);
    g_lua.pushboolean(L, 0); // placeholder
    return 1;
}

int UNC::Closure::islclosure(lua_State* L) {
    if (g_lua.type(L, 1) != Luau::LUA_TFUNCTION) {
        g_lua.pushboolean(L, 0);
        return 1;
    }
    g_lua.pushboolean(L, 1); // placeholder
    return 1;
}

int UNC::Closure::isexecutorclosure(lua_State* L) {
    // Cek apakah function ini didaftarkan oleh executor kita
    // Implementasi: maintain set<void*> dari semua function yg kita push
    g_lua.pushboolean(L, 0);
    return 1;
}

int UNC::Closure::checkcaller(lua_State* L) {
    // Return true jika dipanggil dari executor thread
    g_lua.pushboolean(L, 1);
    return 1;
}

int UNC::Closure::newcclosure(lua_State* L) {
    if (g_lua.type(L, 1) != Luau::LUA_TFUNCTION) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "function expected");
        return 2;
    }
    // Buat C closure wrapper yang memanggil lclosure di dalamnya
    // Real impl: store ref ke lclosure di upvalue, buat cclosure yg call-nya
    g_lua.pushvalue(L, 1); // return fn itu sendiri sebagai placeholder
    return 1;
}

int UNC::Closure::clonefunction(lua_State* L) {
    if (g_lua.type(L, 1) != Luau::LUA_TFUNCTION) {
        g_lua.pushnil(L);
        return 1;
    }
    g_lua.pushvalue(L, 1);
    return 1;
}

int UNC::Closure::loadstring(lua_State* L) {
    size_t len = 0;
    const char* src = g_lua.tolstring(L, 1, &len);
    if (!src) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "string expected");
        return 2;
    }

    size_t nameLen = 0;
    const char* chunkName = g_lua.type(L, 2) == Luau::LUA_TSTRING
        ? g_lua.tolstring(L, 2, &nameLen)
        : "@loadstring";

    if (!g_lua.loadbuffer) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "loadbuffer tidak tersedia");
        return 2;
    }

    int result = g_lua.loadbuffer(L, src, len, chunkName);
    if (result != 0) {
        // Error — stack top adalah pesan error
        g_lua.pushnil(L);
        g_lua.pushvalue(L, -2); // move error msg
        return 2;
    }
    return 1; // return compiled function
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 3: Upvalue
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Upvalue::getupvalues(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    // Real impl: iterate upvalue slots dari LClosure
    return 1;
}

int UNC::Upvalue::getupvalue(lua_State* L) {
    // getupvalue(fn, idx) — return upvalue di index idx
    int idx = static_cast<int>(g_lua.tonumber(L, 2));
    (void)idx;
    g_lua.pushnil(L);
    return 1;
}

int UNC::Upvalue::setupvalue(lua_State* L) {
    // setupvalue(fn, idx, val)
    return 0;
}

int UNC::Upvalue::getupvalueid(lua_State* L) {
    g_lua.pushnil(L);
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 4: Proto
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Proto::getconstants(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    // Real impl: iterate cl->l_proto->k[0..sizek-1]
    return 1;
}

int UNC::Proto::getconstant(lua_State* L) {
    g_lua.pushnil(L);
    return 1;
}

int UNC::Proto::setconstant(lua_State* L) {
    return 0;
}

int UNC::Proto::getprotos(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    return 1;
}

int UNC::Proto::getproto(lua_State* L) {
    g_lua.pushnil(L);
    return 1;
}

int UNC::Proto::getinfo(lua_State* L) {
    g_lua.createtable(L, 0, 4);
    g_lua.pushstring(L, "unknown");
    g_lua.setfield(L, -2, "source");
    g_lua.pushnumber(L, 0);
    g_lua.setfield(L, -2, "linedefined");
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 5: Hooking
// ─────────────────────────────────────────────────────────────────────────────

// Hook storage: original → { hook_fn, original_fn }
static std::unordered_map<void*, int> g_hookRefs; // fn ptr → registry ref

int UNC::Hook::hookfunction(lua_State* L) {
    if (g_lua.type(L, 1) != Luau::LUA_TFUNCTION ||
        g_lua.type(L, 2) != Luau::LUA_TFUNCTION) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "function, function expected");
        return 2;
    }
    // Real impl:
    // 1. Clone original function
    // 2. Patch LClosure->l_proto atau swap C function pointer
    // 3. Store original in registry, return it
    g_lua.pushvalue(L, 1); // return original sebagai placeholder
    return 1;
}

int UNC::Hook::unhookfunction(lua_State* L) {
    return 0;
}

int UNC::Hook::hookmetamethod(lua_State* L) {
    // hookmetamethod(obj, "__index", hook) → original
    if (g_lua.type(L, 1) != Luau::LUA_TUSERDATA &&
        g_lua.type(L, 1) != Luau::LUA_TTABLE) {
        g_lua.pushnil(L);
        return 1;
    }
    g_lua.pushnil(L);
    return 1;
}

int UNC::Hook::replaceclosure(lua_State* L) {
    if (g_lua.type(L, 1) != Luau::LUA_TFUNCTION ||
        g_lua.type(L, 2) != Luau::LUA_TFUNCTION) {
        return 0;
    }
    return 0;
}

int UNC::Hook::ishooked(lua_State* L) {
    g_lua.pushboolean(L, 0);
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 6: Metatable
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Meta::getrawmetatable(lua_State* L) {
    // Bypass __metatable protection dengan akses langsung ke TTable header
    // Real impl: read mt field dari TTable struct tanpa triggering __metatable
    if (!g_lua.gettop(L)) { g_lua.pushnil(L); return 1; }

    // Try normal getmetatable first (akan gagal jika __metatable dilindungi)
    // Real: langsung baca offset mt di TTable
    g_lua.pushnil(L); // placeholder
    return 1;
}

int UNC::Meta::setrawmetatable(lua_State* L) {
    return 0;
}

int UNC::Meta::setreadonly(lua_State* L) {
    // Set readonly flag di TTable header
    // Real impl: TTable->readonly = (uint8_t)lua_toboolean(L, 2)
    return 0;
}

int UNC::Meta::isreadonly(lua_State* L) {
    g_lua.pushboolean(L, 0);
    return 1;
}

int UNC::Meta::getnamecallmethod(lua_State* L) {
    // Ambil method name dari __namecall hook
    // Disimpan di ExtraSpace
    g_lua.pushstring(L, "");
    return 1;
}

int UNC::Meta::setnamecallmethod(lua_State* L) {
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 7: Instance
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Instance::getinstances(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    return 1;
}

int UNC::Instance::getnilinstances(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    return 1;
}

int UNC::Instance::getscripts(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    return 1;
}

int UNC::Instance::getrunningscripts(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    return 1;
}

int UNC::Instance::getconnections(lua_State* L) {
    g_lua.createtable(L, 0, 0);
    return 1;
}

int UNC::Instance::firesignal(lua_State* L) {
    return 0;
}

int UNC::Instance::fireclickdetector(lua_State* L) {
    return 0;
}

int UNC::Instance::firetouchinterest(lua_State* L) {
    return 0;
}

int UNC::Instance::fireproximityprompt(lua_State* L) {
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 8: Filesystem
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Filesystem::readfile(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) { g_lua.pushnil(L); return 1; }

    try {
        fs::path full = SafePath(path);
        std::ifstream f(full, std::ios::binary | std::ios::ate);
        if (!f) {
            g_lua.pushnil(L);
            g_lua.pushstring(L, "File tidak ditemukan");
            return 2;
        }
        std::streamsize size = f.tellg();
        f.seekg(0);
        std::string content(size, '\0');
        f.read(content.data(), size);
        g_lua.pushstring(L, content.c_str());
    } catch (const std::exception& e) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, e.what());
        return 2;
    }
    return 1;
}

int UNC::Filesystem::writefile(lua_State* L) {
    size_t plen = 0, dlen = 0;
    const char* path = g_lua.tolstring(L, 1, &plen);
    const char* data = g_lua.tolstring(L, 2, &dlen);
    if (!path || !data) return 0;

    try {
        fs::path full = SafePath(path);
        fs::create_directories(full.parent_path());
        std::ofstream f(full, std::ios::binary | std::ios::trunc);
        f.write(data, dlen);
    } catch (...) {}
    return 0;
}

int UNC::Filesystem::appendfile(lua_State* L) {
    size_t plen = 0, dlen = 0;
    const char* path = g_lua.tolstring(L, 1, &plen);
    const char* data = g_lua.tolstring(L, 2, &dlen);
    if (!path || !data) return 0;

    try {
        fs::path full = SafePath(path);
        std::ofstream f(full, std::ios::binary | std::ios::app);
        f.write(data, dlen);
    } catch (...) {}
    return 0;
}

int UNC::Filesystem::isfile(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) { g_lua.pushboolean(L, 0); return 1; }
    try {
        g_lua.pushboolean(L, fs::is_regular_file(SafePath(path)) ? 1 : 0);
    } catch (...) { g_lua.pushboolean(L, 0); }
    return 1;
}

int UNC::Filesystem::isfolder(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) { g_lua.pushboolean(L, 0); return 1; }
    try {
        g_lua.pushboolean(L, fs::is_directory(SafePath(path)) ? 1 : 0);
    } catch (...) { g_lua.pushboolean(L, 0); }
    return 1;
}

int UNC::Filesystem::makefolder(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) return 0;
    try { fs::create_directories(SafePath(path)); } catch (...) {}
    return 0;
}

int UNC::Filesystem::delfolder(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) return 0;
    try { fs::remove_all(SafePath(path)); } catch (...) {}
    return 0;
}

int UNC::Filesystem::delfile(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) return 0;
    try { fs::remove(SafePath(path)); } catch (...) {}
    return 0;
}

int UNC::Filesystem::listfiles(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    g_lua.createtable(L, 0, 0);
    if (!path) return 1;

    try {
        int i = 1;
        for (auto& entry : fs::directory_iterator(SafePath(path))) {
            g_lua.pushstring(L, entry.path().filename().string().c_str());
            g_lua.rawseti(L, -2, i++);
        }
    } catch (...) {}
    return 1;
}

int UNC::Filesystem::loadfile(lua_State* L) {
    size_t len = 0;
    const char* path = g_lua.tolstring(L, 1, &len);
    if (!path) { g_lua.pushnil(L); g_lua.pushstring(L, "path expected"); return 2; }

    try {
        fs::path full = SafePath(path);
        std::ifstream f(full, std::ios::binary | std::ios::ate);
        if (!f) { g_lua.pushnil(L); g_lua.pushstring(L, "file not found"); return 2; }
        std::streamsize sz = f.tellg(); f.seekg(0);
        std::string src(sz, '\0');
        f.read(src.data(), sz);

        // Delegate ke loadstring
        g_lua.pushstring(L, src.c_str());
        g_lua.pushstring(L, ("@" + full.string()).c_str());
        return Closure::loadstring(L);
    } catch (const std::exception& e) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, e.what());
        return 2;
    }
}

int UNC::Filesystem::dofile(lua_State* L) {
    int n = loadfile(L);
    if (n == 2) return n; // error
    // loadfile return 1 (function), jalankan dengan pcall
    return g_lua.pcall(L, 0, -1, 0) == 0 ? g_lua.gettop(L) - 1 : 2;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 9: Misc
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Misc::identifyexecutor(lua_State* L) {
    g_lua.pushstring(L, "EXBER");
    g_lua.pushstring(L, "1.0.8");
    return 2;
}

int UNC::Misc::getexecutorname(lua_State* L) {
    g_lua.pushstring(L, "EXBER");
    return 1;
}

int UNC::Misc::gethwid(lua_State* L) {
    // Ambil hardware ID dari volume serial + CPU ID
    DWORD serial = 0;
    GetVolumeInformationA("C:\\", nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
    char buf[64];
    sprintf_s(buf, "EXBER-%08X", serial);
    g_lua.pushstring(L, buf);
    return 1;
}

int UNC::Misc::request(lua_State* L) {
    // HTTP request menggunakan WinINet
    if (g_lua.type(L, 1) != Luau::LUA_TTABLE) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "table expected");
        return 2;
    }

    // Ambil fields dari options table
    g_lua.getfield(L, 1, "Url");
    g_lua.getfield(L, 1, "Method");
    g_lua.getfield(L, 1, "Body");
    g_lua.getfield(L, 1, "Headers");

    size_t urlLen = 0;
    const char* url    = g_lua.tolstring(L, -4, &urlLen);
    const char* method = g_lua.type(L, -3) == Luau::LUA_TSTRING
        ? g_lua.tolstring(L, -3, nullptr) : "GET";

    if (!url) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "Url diperlukan");
        return 2;
    }

    // Parse URL
    URL_COMPONENTSA uc{};
    uc.dwStructSize = sizeof(uc);
    char host[256]{}, path[1024]{};
    uc.lpszHostName  = host;  uc.dwHostNameLength  = sizeof(host);
    uc.lpszUrlPath   = path;  uc.dwUrlPathLength   = sizeof(path);
    if (!InternetCrackUrlA(url, 0, 0, &uc)) {
        g_lua.pushnil(L); g_lua.pushstring(L, "URL tidak valid"); return 2;
    }

    HINTERNET hInet = InternetOpenA("EXBER/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hInet) { g_lua.pushnil(L); g_lua.pushstring(L, "InternetOpen gagal"); return 2; }

    HINTERNET hConn = InternetConnectA(hInet, host, uc.nPort,
                                        nullptr, nullptr,
                                        INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConn) { InternetCloseHandle(hInet); g_lua.pushnil(L); return 1; }

    DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE;
    if (uc.nScheme == INTERNET_SCHEME_HTTPS)
        flags |= INTERNET_FLAG_SECURE;

    HINTERNET hReq = HttpOpenRequestA(hConn, method, path, nullptr, nullptr,
                                       nullptr, flags, 0);
    if (!hReq) { InternetCloseHandle(hConn); InternetCloseHandle(hInet);
                 g_lua.pushnil(L); return 1; }

    HttpSendRequestA(hReq, nullptr, 0, nullptr, 0);

    // Baca response
    std::string body;
    char buf[4096];
    DWORD read = 0;
    while (InternetReadFile(hReq, buf, sizeof(buf), &read) && read > 0)
        body.append(buf, read);

    DWORD statusCode = 0;
    DWORD scLen = sizeof(statusCode);
    HttpQueryInfoA(hReq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
                   &statusCode, &scLen, nullptr);

    InternetCloseHandle(hReq);
    InternetCloseHandle(hConn);
    InternetCloseHandle(hInet);

    // Return response table
    g_lua.createtable(L, 0, 4);
    g_lua.pushnumber(L, (double)statusCode);
    g_lua.setfield(L, -2, "StatusCode");
    g_lua.pushboolean(L, statusCode >= 200 && statusCode < 300 ? 1 : 0);
    g_lua.setfield(L, -2, "Success");
    g_lua.pushstring(L, body.c_str());
    g_lua.setfield(L, -2, "Body");
    g_lua.createtable(L, 0, 0);
    g_lua.setfield(L, -2, "Headers");
    return 1;
}

int UNC::Misc::setclipboard(lua_State* L) {
    size_t len = 0;
    const char* str = g_lua.tolstring(L, 1, &len);
    if (!str) return 0;

    if (!OpenClipboard(nullptr)) return 0;
    EmptyClipboard();
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, len + 1);
    if (hMem) {
        memcpy(GlobalLock(hMem), str, len + 1);
        GlobalUnlock(hMem);
        SetClipboardData(CF_TEXT, hMem);
    }
    CloseClipboard();
    return 0;
}

int UNC::Misc::getclipboard(lua_State* L) {
    if (!OpenClipboard(nullptr)) { g_lua.pushstring(L, ""); return 1; }
    HGLOBAL hMem = GetClipboardData(CF_TEXT);
    if (!hMem) { CloseClipboard(); g_lua.pushstring(L, ""); return 1; }
    const char* str = reinterpret_cast<const char*>(GlobalLock(hMem));
    g_lua.pushstring(L, str ? str : "");
    GlobalUnlock(hMem);
    CloseClipboard();
    return 1;
}

int UNC::Misc::setfflag(lua_State* L) {
    // FFlag manipulation — baca/tulis Roblox FFlag dari registry atau memory
    return 0;
}

int UNC::Misc::getfflag(lua_State* L) {
    g_lua.pushnil(L);
    return 1;
}

int UNC::Misc::messagebox(lua_State* L) {
    size_t tlen = 0, clen = 0;
    const char* text    = g_lua.tolstring(L, 1, &tlen);
    const char* caption = g_lua.type(L, 2) == Luau::LUA_TSTRING
        ? g_lua.tolstring(L, 2, &clen) : "EXBER";
    int type = g_lua.type(L, 3) == Luau::LUA_TNUMBER
        ? (int)g_lua.tonumber(L, 3) : MB_OK;

    int result = MessageBoxA(nullptr, text ? text : "", caption, type);
    g_lua.pushnumber(L, result);
    return 1;
}

int UNC::Misc::queue_on_teleport(lua_State* L) {
    return 0;
}

int UNC::Misc::decompile(lua_State* L) {
    g_lua.pushstring(L, "-- decompiler tidak tersedia");
    return 1;
}

int UNC::Misc::getscriptbytecode(lua_State* L) {
    g_lua.pushstring(L, "");
    return 1;
}

int UNC::Misc::getscripthash(lua_State* L) {
    g_lua.pushstring(L, "0000000000000000");
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 10: Crypto
// ─────────────────────────────────────────────────────────────────────────────

static const char B64_CHARS[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int UNC::Crypto::base64encode(lua_State* L) {
    size_t len = 0;
    const char* src = g_lua.tolstring(L, 1, &len);
    if (!src) { g_lua.pushstring(L, ""); return 1; }

    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint8_t)src[i] << 16;
        if (i+1 < len) v |= (uint8_t)src[i+1] << 8;
        if (i+2 < len) v |= (uint8_t)src[i+2];
        out += B64_CHARS[(v >> 18) & 0x3F];
        out += B64_CHARS[(v >> 12) & 0x3F];
        out += (i+1 < len) ? B64_CHARS[(v >> 6) & 0x3F] : '=';
        out += (i+2 < len) ? B64_CHARS[v & 0x3F]       : '=';
    }
    g_lua.pushstring(L, out.c_str());
    return 1;
}

int UNC::Crypto::base64decode(lua_State* L) {
    size_t len = 0;
    const char* src = g_lua.tolstring(L, 1, &len);
    if (!src) { g_lua.pushstring(L, ""); return 1; }

    static const int8_t dec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
    };

    std::string out;
    for (size_t i = 0; i < len; i += 4) {
        int a = dec[(uint8_t)src[i]];
        int b = (i+1 < len) ? dec[(uint8_t)src[i+1]] : 0;
        int c = (i+2 < len && src[i+2] != '=') ? dec[(uint8_t)src[i+2]] : -1;
        int d = (i+3 < len && src[i+3] != '=') ? dec[(uint8_t)src[i+3]] : -1;
        if (a < 0 || b < 0) break;
        out += (char)((a << 2) | (b >> 4));
        if (c >= 0) out += (char)(((b & 0xF) << 4) | (c >> 2));
        if (d >= 0) out += (char)(((c & 0x3) << 6) | d);
    }
    g_lua.pushstring(L, out.c_str());
    return 1;
}

int UNC::Crypto::hash(lua_State* L) {
    // Implementasi SHA256 / MD5 menggunakan Windows CNG
    // Untuk brevity — return placeholder
    g_lua.pushstring(L, "0000000000000000000000000000000000000000000000000000000000000000");
    return 1;
}

int UNC::Crypto::generatebytes(lua_State* L) {
    int n = (int)g_lua.tonumber(L, 1);
    if (n <= 0 || n > 1024) n = 32;
    std::string bytes(n, '\0');
    for (int i = 0; i < n; i++) bytes[i] = (char)(rand() & 0xFF);
    g_lua.pushstring(L, bytes.c_str());
    return 1;
}

int UNC::Crypto::generatekey(lua_State* L) {
    return generatebytes(L);
}

int UNC::Crypto::encrypt(lua_State* L) {
    // AES-256-CBC via Windows CNG — placeholder
    size_t len = 0;
    const char* data = g_lua.tolstring(L, 1, &len);
    g_lua.pushstring(L, data ? data : "");
    g_lua.pushstring(L, "iv_placeholder_16bytes__");
    return 2;
}

int UNC::Crypto::decrypt(lua_State* L) {
    size_t len = 0;
    const char* data = g_lua.tolstring(L, 1, &len);
    g_lua.pushstring(L, data ? data : "");
    return 1;
}

void UNC::Crypto::RegisterCryptLib(lua_State* L) {
    g_lua.createtable(L, 0, 8);

    lua_pushcfunction(L, base64encode, "base64encode");
    g_lua.setfield(L, -2, "base64encode");
    lua_pushcfunction(L, base64decode, "base64decode");
    g_lua.setfield(L, -2, "base64decode");
    lua_pushcfunction(L, hash, "hash");
    g_lua.setfield(L, -2, "hash");
    lua_pushcfunction(L, encrypt, "encrypt");
    g_lua.setfield(L, -2, "encrypt");
    lua_pushcfunction(L, decrypt, "decrypt");
    g_lua.setfield(L, -2, "decrypt");
    lua_pushcfunction(L, generatekey, "generatekey");
    g_lua.setfield(L, -2, "generatekey");
    lua_pushcfunction(L, generatebytes, "generatebytes");
    g_lua.setfield(L, -2, "generatebytes");

    g_lua.setfield(L, LUA_GLOBALSINDEX, "crypt");
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 11: Input
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Input::isrbxactive(lua_State* L) {
    HWND fg = GetForegroundWindow();
    char cls[64]{};
    GetClassNameA(fg, cls, sizeof(cls));
    bool active = (strcmp(cls, "WINDOWSCLIENT") == 0); // Roblox window class
    g_lua.pushboolean(L, active ? 1 : 0);
    return 1;
}

int UNC::Input::isgameactive(lua_State* L) {
    return isrbxactive(L);
}

static void SendMouseClick(int btn, bool down) {
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = down
        ? (btn == 0 ? MOUSEEVENTF_LEFTDOWN  : MOUSEEVENTF_RIGHTDOWN)
        : (btn == 0 ? MOUSEEVENTF_LEFTUP    : MOUSEEVENTF_RIGHTUP);
    SendInput(1, &inp, sizeof(inp));
}

int UNC::Input::mouse1click(lua_State* L) {
    SendMouseClick(0, true);
    Sleep(10);
    SendMouseClick(0, false);
    return 0;
}
int UNC::Input::mouse2click(lua_State* L) {
    SendMouseClick(1, true);
    Sleep(10);
    SendMouseClick(1, false);
    return 0;
}
int UNC::Input::mouse1press(lua_State* L)   { SendMouseClick(0, true);  return 0; }
int UNC::Input::mouse1release(lua_State* L) { SendMouseClick(0, false); return 0; }
int UNC::Input::mouse2press(lua_State* L)   { SendMouseClick(1, true);  return 0; }
int UNC::Input::mouse2release(lua_State* L) { SendMouseClick(1, false); return 0; }

int UNC::Input::mousemoverel(lua_State* L) {
    int x = (int)g_lua.tonumber(L, 1);
    int y = (int)g_lua.tonumber(L, 2);
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = MOUSEEVENTF_MOVE;
    inp.mi.dx = x; inp.mi.dy = y;
    SendInput(1, &inp, sizeof(inp));
    return 0;
}

int UNC::Input::mousemoveabs(lua_State* L) {
    int x = (int)g_lua.tonumber(L, 1);
    int y = (int)g_lua.tonumber(L, 2);
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    inp.mi.dx = (x * 65535) / sw;
    inp.mi.dy = (y * 65535) / sh;
    SendInput(1, &inp, sizeof(inp));
    return 0;
}

int UNC::Input::mousescroll(lua_State* L) {
    int dir = (int)g_lua.tonumber(L, 1);
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = MOUSEEVENTF_WHEEL;
    inp.mi.mouseData = dir > 0 ? WHEEL_DELTA : (DWORD)(-WHEEL_DELTA);
    SendInput(1, &inp, sizeof(inp));
    return 0;
}

int UNC::Input::keypress(lua_State* L) {
    int vk = (int)g_lua.tonumber(L, 1);
    INPUT inp{};
    inp.type = INPUT_KEYBOARD;
    inp.ki.wVk = (WORD)vk;
    SendInput(1, &inp, sizeof(inp));
    return 0;
}

int UNC::Input::keyrelease(lua_State* L) {
    int vk = (int)g_lua.tonumber(L, 1);
    INPUT inp{};
    inp.type = INPUT_KEYBOARD;
    inp.ki.wVk = (WORD)vk;
    inp.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &inp, sizeof(inp));
    return 0;
}

int UNC::Input::keyclick(lua_State* L) {
    keypress(L);
    Sleep(10);
    keyrelease(L);
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Drawing lib — placeholder, implementasi penuh butuh Roblox Drawing API hook
// ─────────────────────────────────────────────────────────────────────────────

int UNC::Drawing::drawing_new(lua_State* L) {
    g_lua.createtable(L, 0, 8);
    g_lua.pushboolean(L, 1); g_lua.setfield(L, -2, "Visible");
    g_lua.pushnumber(L, 1);  g_lua.setfield(L, -2, "Thickness");
    g_lua.pushnumber(L, 1);  g_lua.setfield(L, -2, "Transparency");
    lua_pushcfunction(L, drawobj_remove, "Remove");
    g_lua.setfield(L, -2, "Remove");
    return 1;
}

int UNC::Drawing::drawobj_remove(lua_State* L) { return 0; }
int UNC::Drawing::drawobj_index(lua_State* L) { g_lua.pushnil(L); return 1; }
int UNC::Drawing::drawobj_newindex(lua_State* L) { return 0; }
int UNC::Drawing::cleardrawcache(lua_State* L) { return 0; }
int UNC::Drawing::isrenderobj(lua_State* L) { g_lua.pushboolean(L, 0); return 1; }
int UNC::Drawing::getrenderproperty(lua_State* L) { g_lua.pushnil(L); return 1; }
int UNC::Drawing::setrenderproperty(lua_State* L) { return 0; }

void UNC::Drawing::RegisterDrawingLib(lua_State* L) {
    g_lua.createtable(L, 0, 4);
    lua_pushcfunction(L, drawing_new, "new");
    g_lua.setfield(L, -2, "new");
    lua_pushcfunction(L, cleardrawcache, "cleardrawcache");
    g_lua.setfield(L, -2, "cleardrawcache");
    g_lua.setfield(L, LUA_GLOBALSINDEX, "Drawing");
}

// ─────────────────────────────────────────────────────────────────────────────
//  Registry::RegisterAll — daftarkan semua UNC function ke global env
// ─────────────────────────────────────────────────────────────────────────────
void UNC::Registry::Reg(lua_State* L, const char* name, lua_CFunction fn,
                         std::initializer_list<const char*> aliases) {
    if (!g_lua.pushcclosure || !g_lua.setfield) return;
    lua_pushcfunction(L, fn, name);
    g_lua.setfield(L, LUA_GLOBALSINDEX, name);
    for (auto alias : aliases) {
        lua_pushcfunction(L, fn, alias);
        g_lua.setfield(L, LUA_GLOBALSINDEX, alias);
    }
}

void UNC::Registry::RegisterAll(lua_State* L) {
    // ── Environment ───────────────────────────────────────────────────────────
    Reg(L, "getgenv",          Env::getgenv);
    Reg(L, "getrenv",          Env::getrenv);
    Reg(L, "getmenv",          Env::getmenv);
    Reg(L, "getsenv",          Env::getsenv);
    Reg(L, "getfenv",          Env::getfenv);
    Reg(L, "setfenv",          Env::setfenv);
    Reg(L, "getloadedmodules", Env::getloadedmodules);
    Reg(L, "getrequire",       Env::getrequire);

    // ── Closure ───────────────────────────────────────────────────────────────
    Reg(L, "iscclosure",          Closure::iscclosure);
    Reg(L, "islclosure",          Closure::islclosure);
    Reg(L, "isexecutorclosure",   Closure::isexecutorclosure,
                                  {"checkclosure"});
    Reg(L, "checkcaller",         Closure::checkcaller);
    Reg(L, "newcclosure",         Closure::newcclosure);
    Reg(L, "clonefunction",       Closure::clonefunction,  {"clonefunc"});
    Reg(L, "loadstring",          Closure::loadstring);

    // ── Upvalue ───────────────────────────────────────────────────────────────
    Reg(L, "getupvalues",    Upvalue::getupvalues);
    Reg(L, "getupvalue",     Upvalue::getupvalue);
    Reg(L, "setupvalue",     Upvalue::setupvalue);
    Reg(L, "getupvalueid",   Upvalue::getupvalueid);

    // ── Proto / Constants ─────────────────────────────────────────────────────
    Reg(L, "getconstants",   Proto::getconstants);
    Reg(L, "getconstant",    Proto::getconstant);
    Reg(L, "setconstant",    Proto::setconstant);
    Reg(L, "getprotos",      Proto::getprotos);
    Reg(L, "getproto",       Proto::getproto);

    // debug.getinfo alias
    g_lua.getfield(L, LUA_GLOBALSINDEX, "debug");
    if (g_lua.type(L, -1) == Luau::LUA_TTABLE) {
        lua_pushcfunction(L, Proto::getinfo, "getinfo");
        g_lua.setfield(L, -2, "getinfo");
    }
    lua_pop(L, 1);

    // ── Hooking ───────────────────────────────────────────────────────────────
    Reg(L, "hookfunction",     Hook::hookfunction,   {"replaceclosure"});
    Reg(L, "unhookfunction",   Hook::unhookfunction);
    Reg(L, "hookmetamethod",   Hook::hookmetamethod);
    Reg(L, "ishooked",         Hook::ishooked);

    // ── Metatable ─────────────────────────────────────────────────────────────
    Reg(L, "getrawmetatable",   Meta::getrawmetatable);
    Reg(L, "setrawmetatable",   Meta::setrawmetatable);
    Reg(L, "setreadonly",       Meta::setreadonly);
    Reg(L, "isreadonly",        Meta::isreadonly);
    Reg(L, "getnamecallmethod", Meta::getnamecallmethod);
    Reg(L, "setnamecallmethod", Meta::setnamecallmethod);

    // ── Instance ─────────────────────────────────────────────────────────────
    Reg(L, "getinstances",       Instance::getinstances);
    Reg(L, "getnilinstances",    Instance::getnilinstances);
    Reg(L, "getscripts",         Instance::getscripts);
    Reg(L, "getrunningscripts",  Instance::getrunningscripts);
    Reg(L, "getconnections",     Instance::getconnections);
    Reg(L, "firesignal",         Instance::firesignal);
    Reg(L, "fireclickdetector",  Instance::fireclickdetector);
    Reg(L, "firetouchinterest",  Instance::firetouchinterest);
    Reg(L, "fireproximityprompt",Instance::fireproximityprompt);

    // ── Filesystem ───────────────────────────────────────────────────────────
    Reg(L, "readfile",    Filesystem::readfile);
    Reg(L, "writefile",   Filesystem::writefile);
    Reg(L, "appendfile",  Filesystem::appendfile);
    Reg(L, "isfile",      Filesystem::isfile);
    Reg(L, "isfolder",    Filesystem::isfolder);
    Reg(L, "makefolder",  Filesystem::makefolder);
    Reg(L, "delfolder",   Filesystem::delfolder);
    Reg(L, "delfile",     Filesystem::delfile);
    Reg(L, "listfiles",   Filesystem::listfiles);
    Reg(L, "loadfile",    Filesystem::loadfile);
    Reg(L, "dofile",      Filesystem::dofile);

    // ── Misc ─────────────────────────────────────────────────────────────────
    Reg(L, "identifyexecutor",  Misc::identifyexecutor);
    Reg(L, "getexecutorname",   Misc::getexecutorname);
    Reg(L, "gethwid",           Misc::gethwid);
    Reg(L, "request",           Misc::request,       {"http_request"});
    Reg(L, "setclipboard",      Misc::setclipboard,  {"toclipboard"});
    Reg(L, "getclipboard",      Misc::getclipboard);
    Reg(L, "setfflag",          Misc::setfflag);
    Reg(L, "getfflag",          Misc::getfflag);
    Reg(L, "messagebox",        Misc::messagebox);
    Reg(L, "queue_on_teleport", Misc::queue_on_teleport);
    Reg(L, "decompile",         Misc::decompile);
    Reg(L, "getscriptbytecode", Misc::getscriptbytecode);
    Reg(L, "getscripthash",     Misc::getscripthash);

    // ── http table ───────────────────────────────────────────────────────────
    g_lua.createtable(L, 0, 1);
    lua_pushcfunction(L, Misc::request, "request");
    g_lua.setfield(L, -2, "request");
    g_lua.setfield(L, LUA_GLOBALSINDEX, "http");

    // ── Crypto ───────────────────────────────────────────────────────────────
    Crypto::RegisterCryptLib(L);
    // base64 standalone aliases
    Reg(L, "base64_encode", Crypto::base64encode, {"base64encode"});
    Reg(L, "base64_decode", Crypto::base64decode, {"base64decode"});

    // ── Input ────────────────────────────────────────────────────────────────
    Reg(L, "isrbxactive",    Input::isrbxactive, {"isgameactive"});
    Reg(L, "mouse1click",    Input::mouse1click);
    Reg(L, "mouse2click",    Input::mouse2click);
    Reg(L, "mouse1press",    Input::mouse1press);
    Reg(L, "mouse1release",  Input::mouse1release);
    Reg(L, "mouse2press",    Input::mouse2press);
    Reg(L, "mouse2release",  Input::mouse2release);
    Reg(L, "mousemoverel",   Input::mousemoverel);
    Reg(L, "mousemoveabs",   Input::mousemoveabs);
    Reg(L, "mousescroll",    Input::mousescroll);
    Reg(L, "keypress",       Input::keypress);
    Reg(L, "keyrelease",     Input::keyrelease);
    Reg(L, "keyclick",       Input::keyclick);

    // ── Drawing ──────────────────────────────────────────────────────────────
    Drawing::RegisterDrawingLib(L);
}
