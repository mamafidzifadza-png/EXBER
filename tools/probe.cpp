// ─────────────────────────────────────────────────────────────────────────────
//  exber_probe — external attach diagnostics
//
//  Answers three questions without touching Roblox:
//    1. Can we find and open the client?
//    2. Do we have read access to its image (Hyperion usually allows reads)?
//    3. Does offsets.json match the running build?
//
//  Exit code 0 when attach + read succeed, 1 otherwise.
// ─────────────────────────────────────────────────────────────────────────────

#include <Windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "rbx/memory.hpp"
#include "rbx/offsets.hpp"
#include "rbx/pattern.hpp"
#include "rbx/process.hpp"

namespace {

struct Options {
    DWORD       pid = 0;
    std::string pattern;
};

Options ParseCommandLine(int argc, wchar_t** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--pid" && i + 1 < argc) {
            options.pid = static_cast<DWORD>(_wtoi(argv[++i]));
        } else if (arg == L"--pattern" && i + 1 < argc) {
            options.pattern = Rbx::Utf8FromWide(argv[++i]);
        }
    }
    return options;
}

std::wstring ExecutableDirectory() {
    wchar_t path[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) return L".";
    std::wstring text(path);
    size_t slash = text.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : text.substr(0, slash);
}

void Line(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::printf("\n");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    Options options = ParseCommandLine(argc, argv);

    Line("EXBER probe — external attach diagnostics");
    Line("elevated: %s", Rbx::IsElevated() ? "yes" : "no");

    DWORD pid = options.pid;
    if (pid == 0) pid = Rbx::FindProcessId(L"RobloxPlayerBeta.exe");

    if (pid == 0) {
        Line("RobloxPlayerBeta.exe: not running");
        return 1;
    }
    Line("RobloxPlayerBeta.exe: PID %lu", pid);

    Rbx::Process process;
    if (!process.AttachPid(pid)) {
        Line("attach failed: %s", Rbx::Utf8FromWide(process.LastError()).c_str());
        return 1;
    }

    Rbx::ModuleInfo module = process.MainModule();
    std::wstring    version = process.Version();

    Line("image:   %s", Rbx::Utf8FromWide(module.path).c_str());
    Line("version: %s", Rbx::Utf8FromWide(version).c_str());
    Line("base:    %s", Rbx::Hex(module.base).c_str());
    Line("size:    %u bytes (%.1f MiB)", module.size,
         static_cast<double>(module.size) / (1024.0 * 1024.0));

    if (module.base == 0 || module.size == 0) {
        Line("module info unavailable — cannot continue");
        return 1;
    }

    Rbx::Memory memory(process.Handle());

    uint16_t dosMagic = 0;
    if (!memory.Read(module.base, dosMagic)) {
        Line("read test: FAILED (cannot read image base)");
        return 1;
    }
    Line("read test: ok (DOS magic 0x%04X)", dosMagic);

    // A couple of bytes from the entry point region prove the read path works
    // deeper than the first page.
    uint8_t probe[8] = {};
    if (memory.Read(module.base + 0x1000, probe, sizeof(probe))) {
        std::string hex;
        char        byte[4] = {};
        for (uint8_t value : probe) {
            std::snprintf(byte, sizeof(byte), "%02X ", value);
            hex += byte;
        }
        Line("text[0]:  %s", hex.c_str());
    } else {
        Line("text[0]:  unavailable (page not readable)");
    }

    std::wstring offsetsPath = ExecutableDirectory() + L"\\offsets.json";
    Rbx::OffsetStore store;
    bool loaded = store.Load(offsetsPath);
    std::string versionUtf8 = Rbx::Utf8FromWide(version);

    if (loaded) {
        Line("offsets:  %zu version buckets", store.Versions().size());
        auto keys = store.Keys(versionUtf8);
        Line("offsets for %s: %zu keys", versionUtf8.c_str(), keys.size());
        for (const auto& key : keys) {
            auto value = store.Get(versionUtf8, key);
            Line("  %-28s %s", key.c_str(),
                 value ? Rbx::Hex(static_cast<uintptr_t>(*value)).c_str() : "?");
        }
    } else {
        Line("offsets:  %s", store.Error().c_str());
    }

    if (!options.pattern.empty()) {
        auto pattern = Rbx::Pattern::Parse(options.pattern);
        if (!pattern) {
            Line("pattern:  invalid AOB string");
            return 1;
        }

        Rbx::Scanner scanner(memory, module.base, module.size);
        auto found = scanner.Find(*pattern);
        if (found) {
            uintptr_t address = *found;
            Line("pattern:  %s (rva %s)", Rbx::Hex(address).c_str(),
                 Rbx::Hex(address - module.base).c_str());
        } else {
            Line("pattern:  not found in %u bytes", module.size);
        }
    }

    return 0;
}
