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
#include <TlHelp32.h>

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
    uintptr_t   readAddress = 0;
    size_t      readSize = 0;
    bool        listModules = false;
};

Options ParseCommandLine(int argc, wchar_t** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--pid" && i + 1 < argc) {
            options.pid = static_cast<DWORD>(_wtoi(argv[++i]));
        } else if (arg == L"--pattern" && i + 1 < argc) {
            options.pattern = Rbx::Utf8FromWide(argv[++i]);
        } else if (arg == L"--modules") {
            options.listModules = true;
        } else if (arg == L"--read" && i + 2 < argc) {
            options.readAddress = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
            options.readSize = static_cast<size_t>(_wcstoui64(argv[++i], nullptr, 0));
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

void PrintModules(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) {
        Line("modules: snapshot failed (error %lu)", GetLastError());
        return;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    Line("modules:");
    if (Module32FirstW(snapshot, &entry)) {
        do {
            Line("  %-32s %s %8u KiB", Rbx::Utf8FromWide(entry.szModule).c_str(),
                 Rbx::Hex(reinterpret_cast<uintptr_t>(entry.modBaseAddr)).c_str(),
                 entry.modBaseSize / 1024);
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

void DumpMemory(const Rbx::Memory& memory, uintptr_t address, size_t size) {
    if (size == 0) return;

    std::vector<uint8_t> buffer(size);
    if (!memory.Read(address, buffer.data(), size)) {
        Line("read failed at %s (%zu bytes)", Rbx::Hex(address).c_str(), size);
        return;
    }

    for (size_t row = 0; row < size; row += 16) {
        std::printf("%s  ", Rbx::Hex(address + row).c_str());
        for (size_t i = 0; i < 16; ++i) {
            if (row + i < size) std::printf("%02X ", buffer[row + i]);
            else                std::printf("   ");
        }
        std::printf(" ");
        for (size_t i = 0; i < 16 && row + i < size; ++i) {
            uint8_t c = buffer[row + i];
            std::printf("%c", (c >= 0x20 && c < 0x7F) ? c : '.');
        }
        std::printf("\n");
    }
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
    if (options.pid != 0) Line("process: PID %lu", pid);
    else                  Line("RobloxPlayerBeta.exe: PID %lu", pid);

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

    if (options.listModules) PrintModules(pid);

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

    if (options.readSize > 0) {
        Line("memory dump:");
        DumpMemory(memory, options.readAddress, options.readSize);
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
