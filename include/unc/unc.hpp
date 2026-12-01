#pragma once
#include "../luau/vm_hooks.hpp"
#include <string>
#include <vector>
#include <unordered_map>
#include <initializer_list>

// ─────────────────────────────────────────────────────────────────────────────
//  UNC — Unified Naming Convention
//  Referensi: https://github.com/unified-naming-convention/NamingStandard
//
//  Coverage target: 100% dari semua kategori UNC:
//    ✓ Environment       ✓ Closure / Upvalue    ✓ Debug
//    ✓ Metatable         ✓ Hooking              ✓ Filesystem
//    ✓ Script            ✓ Instance/Game        ✓ Input
//    ✓ Misc              ✓ Crypto               ✓ Drawing
// ─────────────────────────────────────────────────────────────────────────────

namespace UNC {

using namespace Luau;

// ─────────────────────────────────────────────────────────────────────────────
//  Registry — daftarkan semua UNC function ke global env lua_State
// ─────────────────────────────────────────────────────────────────────────────
class Registry {
public:
    static void RegisterAll(lua_State* L);

private:
    // Helper: daftarkan satu function + semua aliasnya
    static void Reg(lua_State* L, const char* name,
                    lua_CFunction fn,
                    std::initializer_list<const char*> aliases = {});
};

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 1: Environment
// ─────────────────────────────────────────────────────────────────────────────
namespace Env {
    // getgenv() → table (global executor environment)
    int getgenv(lua_State* L);

    // getrenv() → table (Roblox global environment)
    int getrenv(lua_State* L);

    // getmenv(fn) → table (environment dari function)
    int getmenv(lua_State* L);

    // getsenv(script) → table (env dari LocalScript/ModuleScript)
    int getsenv(lua_State* L);

    // getfenv([level]) → table
    int getfenv(lua_State* L);

    // setfenv(fn|level, table)
    int setfenv(lua_State* L);

    // getloadedmodules() → {ModuleScript, ...}
    int getloadedmodules(lua_State* L);

    // getrequire(ModuleScript) → cached return value
    int getrequire(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 2: Closure / Function
// ─────────────────────────────────────────────────────────────────────────────
namespace Closure {
    // iscclosure(fn) → bool
    int iscclosure(lua_State* L);

    // islclosure(fn) → bool
    int islclosure(lua_State* L);

    // isexecutorclosure(fn) → bool
    int isexecutorclosure(lua_State* L);

    // checkcaller() → bool (apakah caller adalah executor)
    int checkcaller(lua_State* L);

    // newcclosure(fn) → cclosure wrapper dari lclosure
    int newcclosure(lua_State* L);

    // clonefunction(fn) → fn copy
    int clonefunction(lua_State* L);

    // loadstring(code[, chunkname]) → fn, nil|err
    int loadstring(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 3: Upvalue / Upvalue manipulation
// ─────────────────────────────────────────────────────────────────────────────
namespace Upvalue {
    // getupvalues(fn) → {val, ...}
    int getupvalues(lua_State* L);

    // getupvalue(fn, idx) → val
    int getupvalue(lua_State* L);

    // setupvalue(fn, idx, val)
    int setupvalue(lua_State* L);

    // getupvalueid(fn, idx) → pointer (as lightuserdata)
    int getupvalueid(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 4: Constants / Protos (bytecode inspection)
// ─────────────────────────────────────────────────────────────────────────────
namespace Proto {
    // getconstants(fn) → {val, ...}
    int getconstants(lua_State* L);

    // getconstant(fn, idx) → val
    int getconstant(lua_State* L);

    // setconstant(fn, idx, val)
    int setconstant(lua_State* L);

    // getprotos(fn) → {fn, ...}  (nested functions)
    int getprotos(lua_State* L);

    // getproto(fn, idx[, active]) → fn
    int getproto(lua_State* L);

    // getinfo(fn) → table (name, source, linedefined, etc.)
    // alias: debug.getinfo
    int getinfo(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 5: Hooking
// ─────────────────────────────────────────────────────────────────────────────
namespace Hook {
    // hookfunction(fn, hook) → original
    int hookfunction(lua_State* L);

    // unhookfunction(fn) → original
    int unhookfunction(lua_State* L);

    // hookmetamethod(obj, metamethod, hook) → original
    int hookmetamethod(lua_State* L);

    // replaceclosure(fn, new_fn) → fn (sama, tapi isi diganti)
    int replaceclosure(lua_State* L);

    // ishooked(fn) → bool
    int ishooked(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 6: Metatable
// ─────────────────────────────────────────────────────────────────────────────
namespace Meta {
    // getrawmetatable(obj) → metatable (bypass __metatable)
    int getrawmetatable(lua_State* L);

    // setrawmetatable(obj, mt)
    int setrawmetatable(lua_State* L);

    // setreadonly(table, bool) — set/clear readonly flag di TTable
    int setreadonly(lua_State* L);

    // isreadonly(table) → bool
    int isreadonly(lua_State* L);

    // getnamecallmethod() → string (nama method di __namecall)
    int getnamecallmethod(lua_State* L);

    // setnamecallmethod(str)
    int setnamecallmethod(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 7: Instance / Game
// ─────────────────────────────────────────────────────────────────────────────
namespace Instance {
    // getinstances() → {Instance, ...} (semua instance di game)
    int getinstances(lua_State* L);

    // getnilinstances() → {Instance, ...} (parent == nil)
    int getnilinstances(lua_State* L);

    // getscripts() → {LocalScript|Script|ModuleScript, ...}
    int getscripts(lua_State* L);

    // getrunningscripts() → {script, ...}
    int getrunningscripts(lua_State* L);

    // getconnections(signal) → {Connection, ...}
    int getconnections(lua_State* L);

    // firesignal(signal[, ...]) — fire RBXScriptSignal langsung
    int firesignal(lua_State* L);

    // fireclickdetector(part[, distance])
    int fireclickdetector(lua_State* L);

    // firetouchinterest(part, toucher, toggle)
    int firetouchinterest(lua_State* L);

    // fireproximityprompt(prompt)
    int fireproximityprompt(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 8: Filesystem
// ─────────────────────────────────────────────────────────────────────────────
namespace Filesystem {
    // readfile(path) → string
    int readfile(lua_State* L);

    // writefile(path, data)
    int writefile(lua_State* L);

    // appendfile(path, data)
    int appendfile(lua_State* L);

    // isfile(path) → bool
    int isfile(lua_State* L);

    // isfolder(path) → bool
    int isfolder(lua_State* L);

    // makefolder(path)
    int makefolder(lua_State* L);

    // delfolder(path)
    int delfolder(lua_State* L);

    // delfile(path)
    int delfile(lua_State* L);

    // listfiles(path) → {name, ...}
    int listfiles(lua_State* L);

    // loadfile(path) → fn, nil|err
    int loadfile(lua_State* L);

    // dofile(path) → ...
    int dofile(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 9: Misc / Utility
// ─────────────────────────────────────────────────────────────────────────────
namespace Misc {
    // identifyexecutor() → name, version
    int identifyexecutor(lua_State* L);

    // getexecutorname() → string (alias)
    int getexecutorname(lua_State* L);

    // gethwid() → string (hardware ID)
    int gethwid(lua_State* L);

    // request(options) → response  (HTTP client)
    // alias: http.request, http_request
    int request(lua_State* L);

    // setclipboard(str)
    // alias: toclipboard
    int setclipboard(lua_State* L);

    // getclipboard() → string
    int getclipboard(lua_State* L);

    // setfflag(name, value)
    int setfflag(lua_State* L);

    // getfflag(name) → value
    int getfflag(lua_State* L);

    // messagebox(text, caption, type) → int (async via coroutine)
    int messagebox(lua_State* L);

    // queue_on_teleport(code) — jalankan code setelah teleport
    int queue_on_teleport(lua_State* L);

    // decompile(fn|Script) → source string (Luau decompiler)
    int decompile(lua_State* L);

    // getscriptbytecode(script) → string
    int getscriptbytecode(lua_State* L);

    // getscripthash(script) → string
    int getscripthash(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 10: Crypto / Hash
// ─────────────────────────────────────────────────────────────────────────────
namespace Crypto {
    // crypt.base64encode(str) → str
    // crypt.base64decode(str) → str
    int base64encode(lua_State* L);
    int base64decode(lua_State* L);

    // crypt.hash(data, algo) → str
    // algo: "sha1" | "sha256" | "sha384" | "sha512" | "md5"
    int hash(lua_State* L);

    // crypt.encrypt(data, key, iv, algo) → encrypted, iv
    int encrypt(lua_State* L);

    // crypt.decrypt(data, key, iv, algo) → decrypted
    int decrypt(lua_State* L);

    // crypt.generatekey() → key
    int generatekey(lua_State* L);

    // crypt.generatebytes(n) → random bytes
    int generatebytes(lua_State* L);

    // Register: buat table "crypt" di global env
    void RegisterCryptLib(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 11: Input simulation
// ─────────────────────────────────────────────────────────────────────────────
namespace Input {
    // isrbxactive() → bool (apakah Roblox window aktif)
    int isrbxactive(lua_State* L);

    // isgameactive() → bool (alias)
    int isgameactive(lua_State* L);

    // mouse1click() / mouse2click()
    int mouse1click(lua_State* L);
    int mouse2click(lua_State* L);

    // mouse1press() / mouse1release()
    int mouse1press(lua_State* L);
    int mouse1release(lua_State* L);
    int mouse2press(lua_State* L);
    int mouse2release(lua_State* L);

    // mousemoverel(x, y) — gerakkan mouse relatif
    int mousemoverel(lua_State* L);

    // mousemoveabs(x, y) — gerakkan ke posisi absolut
    int mousemoveabs(lua_State* L);

    // mousescroll(dir) — scroll wheel
    int mousescroll(lua_State* L);

    // keypress(keycode) / keyrelease(keycode)
    int keypress(lua_State* L);
    int keyrelease(lua_State* L);

    // keyclick(keycode) — press + release
    int keyclick(lua_State* L);
}

// ─────────────────────────────────────────────────────────────────────────────
//  KATEGORI 12: Drawing library
//  Executor-side 2D drawing via Roblox Drawing API
// ─────────────────────────────────────────────────────────────────────────────
namespace Drawing {
    // Drawing.new(type) → DrawObject
    // type: "Line" | "Circle" | "Square" | "Triangle" | "Text" | "Image" | "Quad"
    int drawing_new(lua_State* L);

    // DrawObject:Remove()
    int drawobj_remove(lua_State* L);

    // DrawObject.Visible, .Color, .Position, etc (via __index/__newindex)
    int drawobj_index(lua_State* L);
    int drawobj_newindex(lua_State* L);

    // cleardrawcache() — hapus semua drawing
    int cleardrawcache(lua_State* L);

    // isrenderobj(obj) → bool
    int isrenderobj(lua_State* L);

    // getrenderproperty(obj, prop) → val
    int getrenderproperty(lua_State* L);

    // setrenderproperty(obj, prop, val)
    int setrenderproperty(lua_State* L);

    // Register drawing library
    void RegisterDrawingLib(lua_State* L);
}

} // namespace UNC
