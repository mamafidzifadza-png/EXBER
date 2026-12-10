#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

// ─────────────────────────────────────────────────────────────────────────────
//  Execution bridge — hands a script to an engine that already lives in Roblox.
//
//  Roblox 0.750 runs Hyperion, so nothing of ours can be loaded into the
//  client: CreateRemoteThread is rejected, SetWindowsHookEx never maps the
//  module and both LoadLibraryW and LdrLoadDll are neutered inside the process.
//  EXBER therefore stays a front-end and speaks to whichever executor the user
//  already runs, through bridge.json:
//
//    { "type": "http",  "url": "http://127.0.0.1:19283/loadstring?pid={pid}" }
//    { "type": "pipe",  "pipe": "\\\\.\\pipe\\some-engine", "encoding": "base64" }
//    { "type": "folder", "path": "C:\\some-executor\\autoexec" }
//
//  Placeholders available in "url" and "body": {code}, {pid}, {name}.
// ─────────────────────────────────────────────────────────────────────────────

namespace Exber::Bridge {

enum class Kind {
    None,    // no bridge configured, the host keeps its own pipeline
    Http,
    Pipe,
    Folder,
};

struct Config {
    Kind        kind        = Kind::None;
    std::string pipeName;                 // \\.\pipe\<name>
    std::string url;                      // full URL for the Http kind
    std::string method      = "POST";
    std::string body        = "{code}";   // request body template
    std::string contentType = "text/plain";
    std::string folder;                   // inbox directory for the Folder kind
    bool        base64      = false;      // encode the payload as Base64
    int         timeoutMs   = 5000;
};

struct Result {
    bool        ok = false;
    std::string error;
    std::string detail;
};

// Reads bridge.json. Returns false when the file is missing or unreadable; a
// file with "type":"none" loads fine and reports Kind::None.
bool LoadConfig(const std::filesystem::path& path, Config& config);

std::string Describe(const Config& config);

Result Execute(const Config& config, const std::string& code, std::uint32_t pid,
               const std::string& scriptName);

} // namespace Exber::Bridge
