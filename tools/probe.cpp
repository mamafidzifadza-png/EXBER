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
#include <cstring>
#include <cctype>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "rbx/bytecode.hpp"
#include "rbx/memory.hpp"
#include "rbx/offsets.hpp"
#include "rbx/pattern.hpp"
#include "rbx/process.hpp"
#include "rbx/script.hpp"

namespace {

// Built-in probe payload: enough to prove bytecode reached the VM and ran.
constexpr const char* kDefaultPayload =
    "script.Parent = nil\n"
    "coroutine.wrap(function()\n"
    "    print(\"[EXBER] external bytecode executed\")\n"
    "    warn(\"[EXBER] external bytecode executed\")\n"
    "end)()\n"
    "while task.wait(9e9) do task.wait(9e9) end\n";

struct Options {
    DWORD       pid = 0;
    std::string pattern;
    uintptr_t   readAddress = 0;
    size_t      readSize = 0;
    uintptr_t   inspectAddress = 0;
    size_t      inspectSize = 0;
    uintptr_t   findRef = 0;
    bool        hasFindRef = false;
    uintptr_t   childrenOf = 0;
    uintptr_t   nameOf = 0;
    uintptr_t   fakeDataModelOf = 0;
    uintptr_t   treeOf = 0;
    int         treeDepth = 3;
    std::vector<std::string> path;
    bool        resolve = false;
    bool        logSeed = false;
    bool        listModules = false;
    bool        exec = false;
    bool        noTrigger = false;
    std::string execPath;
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
        } else if (arg == L"--inspect" && i + 2 < argc) {
            options.inspectAddress = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
            options.inspectSize = static_cast<size_t>(_wcstoui64(argv[++i], nullptr, 0));
        } else if (arg == L"--findref" && i + 1 < argc) {
            options.findRef = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
            options.hasFindRef = true;
        } else if (arg == L"--logseed") {
            options.logSeed = true;
        } else if (arg == L"--children" && i + 1 < argc) {
            options.childrenOf = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
        } else if (arg == L"--name" && i + 1 < argc) {
            options.nameOf = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
        } else if (arg == L"--fakedm" && i + 1 < argc) {
            options.fakeDataModelOf = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
        } else if (arg == L"--resolve") {
            options.resolve = true;
        } else if (arg == L"--exec") {
            options.exec = true;
            if (i + 1 < argc && argv[i + 1][0] != L'-') {
                options.execPath = Rbx::Utf8FromWide(argv[++i]);
            }
        } else if (arg == L"--no-trigger") {
            options.noTrigger = true;
        } else if (arg == L"--tree" && i + 1 < argc) {
            options.treeOf = static_cast<uintptr_t>(_wcstoui64(argv[++i], nullptr, 0));
            if (i + 1 < argc && argv[i + 1][0] != L'-') {
                options.treeDepth = _wtoi(argv[++i]);
            }
        } else if (arg == L"--path" && i + 1 < argc) {
            std::wstring chain = argv[++i];
            size_t start = 0;
            while (start <= chain.size()) {
                size_t comma = chain.find(L',', start);
                if (comma == std::wstring::npos) comma = chain.size();
                std::wstring part = chain.substr(start, comma - start);
                if (!part.empty()) options.path.push_back(Rbx::Utf8FromWide(part));
                if (comma == chain.size()) break;
                start = comma + 1;
            }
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

std::string ReadRbxString(const Rbx::Memory& memory, uintptr_t stringObject);

std::string ReadClassName(const Rbx::Memory& memory, uintptr_t instance) {
    uintptr_t descriptor = 0;
    if (!memory.Read(instance + 0x18, descriptor) || descriptor == 0) return {};

    uintptr_t namePtr = 0;
    if (!memory.Read(descriptor + 0x8, namePtr) || namePtr == 0) return {};
    return ReadRbxString(memory, namePtr);
}

bool IsReadable(const Rbx::Memory& memory, uintptr_t address) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQueryEx(memory.Handle(), reinterpret_cast<LPCVOID>(address), &info,
                       sizeof(info)) == 0)
        return false;
    if (info.State != MEM_COMMIT) return false;
    const DWORD p = info.Protect;
    if (p & PAGE_GUARD) return false;
    return p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY ||
           p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE ||
           p == PAGE_EXECUTE_WRITECOPY;
}

// Walks the qwords of an object and reports which ones point at other instances.
void Inspect(const Rbx::Memory& memory, uintptr_t address, size_t size,
             uintptr_t imageBase, size_t imageSize) {
    for (size_t offset = 0; offset + 8 <= size; offset += 8) {
        uintptr_t value = 0;
        if (!memory.Read(address + offset, value)) {
            Line("  +0x%03zX  <unreadable>", offset);
            return;
        }

        const char* kind = "?";
        if (value == 0) {
            kind = "null";
        } else if (value >= imageBase && value < imageBase + imageSize) {
            kind = "image";
        } else if (IsReadable(memory, value)) {
            kind = "mem";
        } else {
            kind = "bad";
        }

        std::string name = (value && strcmp(kind, "bad") != 0) ? ReadClassName(memory, value) : std::string();
        if (!name.empty()) {
            Line("  +0x%03zX  0x%016llX  %-5s -> \"%s\"", offset,
                 static_cast<unsigned long long>(value), kind, name.c_str());
        } else {
            Line("  +0x%03zX  0x%016llX  %s", offset,
                 static_cast<unsigned long long>(value), kind);
        }
    }
}

// Looks for qwords equal to value in every readable committed region.
void FindRefs(const Rbx::Memory& memory, uintptr_t value) {
    SYSTEM_INFO sys{};
    GetSystemInfo(&sys);

    uintptr_t address = reinterpret_cast<uintptr_t>(sys.lpMinimumApplicationAddress);
    const uintptr_t maxAddress =
        reinterpret_cast<uintptr_t>(sys.lpMaximumApplicationAddress);

    std::vector<uint8_t> buffer(1024 * 1024);
    size_t hits = 0;

    while (address < maxAddress && hits < 20) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQueryEx(memory.Handle(), reinterpret_cast<LPCVOID>(address), &info,
                           sizeof(info)) == 0)
            break;

        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
        const size_t    regionSize = info.RegionSize;

        const bool readable = info.State == MEM_COMMIT &&
                              (info.Protect == PAGE_READONLY || info.Protect == PAGE_READWRITE ||
                               info.Protect == PAGE_WRITECOPY ||
                               info.Protect == PAGE_EXECUTE_READ ||
                               info.Protect == PAGE_EXECUTE_READWRITE ||
                               info.Protect == PAGE_EXECUTE_WRITECOPY);

        if (readable && regionSize <= 256ull * 1024 * 1024) {
            for (size_t offset = 0; offset < regionSize; offset += buffer.size()) {
                const size_t chunk = (std::min)(buffer.size(), regionSize - offset);
                if (!memory.Read(regionBase + offset, buffer.data(), chunk)) continue;

                for (size_t i = 0; i + 8 <= chunk; i += 8) {
                    uintptr_t candidate = 0;
                    memcpy(&candidate, buffer.data() + i, sizeof(candidate));
                    if (candidate == value) {
                        Line("ref: 0x%016llX", static_cast<unsigned long long>(
                                                  regionBase + offset + i));
                        if (++hits >= 20) return;
                    }
                }
            }
        }

        address = regionBase + regionSize;
    }

    if (hits == 0) Line("ref: none");
}

// Roblox logs the DataModel and service pointers at startup; those make good
// seeds for layout discovery.
void PrintLogSeeds() {
    wchar_t local[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) == 0) {
        Line("log: LOCALAPPDATA unavailable");
        return;
    }

    std::filesystem::path dir = std::filesystem::path(local) / L"Roblox" / L"logs";
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        Line("log: %s not found", Rbx::Utf8FromWide(dir.wstring()).c_str());
        return;
    }

    std::filesystem::path newest;
    std::filesystem::file_time_type newestTime{};
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() != L".log") continue;
        auto time = entry.last_write_time(ec);
        if (newest.empty() || time > newestTime) {
            newest = entry.path();
            newestTime = time;
        }
    }

    if (newest.empty()) {
        Line("log: no .log files");
        return;
    }

    Line("log: %s", Rbx::Utf8FromWide(newest.filename().wstring()).c_str());

    std::ifstream file(newest);
    if (!file.is_open()) {
        Line("log: cannot open");
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        for (const char* key : { "dm=0x", "this=0x" }) {
            size_t pos = line.find(key);
            if (pos == std::string::npos) continue;
            pos += strlen(key);
            size_t end = pos;
            while (end < line.size() && isxdigit(static_cast<unsigned char>(line[end]))) ++end;
            if (end == pos) continue;
            Line("seed %s%s", key, line.substr(pos, end - pos).c_str());
        }
    }
}

// Reads a Roblox std::string (size at +0x10, inline data below 16 bytes).
std::string ReadRbxString(const Rbx::Memory& memory, uintptr_t stringObject) {
    size_t length = 0;
    if (!memory.Read(stringObject + 0x10, length)) return {};
    if (length == 0 || length > 512) return {};

    uintptr_t data = stringObject;
    if (length >= 16) {
        if (!memory.Read(stringObject, data) || data == 0) return {};
    }

    std::string text(length, '\0');
    if (!memory.Read(data, text.data(), length)) return {};
    for (char c : text) {
        const unsigned char value = static_cast<unsigned char>(c);
        if (value < 0x20 || value == 0x7F) return {};
    }
    return text;
}

// Tries every plausible field offset until one behaves like a children list:
// container -> [begin, end) of 16-byte entries whose first qword is an Instance.
void TryChildren(const Rbx::Memory& memory, uintptr_t instance) {
    bool found = false;

    for (size_t offset = 0x30; offset <= 0x100; offset += 8) {
        uintptr_t container = 0;
        if (!memory.Read(instance + offset, container) || container == 0) continue;

        uintptr_t begin = 0;
        uintptr_t end = 0;
        if (!memory.Read(container, begin) || !memory.Read(container + 8, end)) continue;
        if (begin == 0 || end <= begin) continue;

        const uintptr_t count = (end - begin) / 16;
        if (count == 0 || count > 1024) continue;

        uintptr_t child = 0;
        if (!memory.Read(begin, child) || child == 0) continue;

        std::string className = ReadClassName(memory, child);
        if (className.empty()) continue;

        found = true;
        Line("children +0x%zX: %llu entries, first = \"%s\"", offset,
             static_cast<unsigned long long>(count), className.c_str());

        for (uintptr_t i = 0; i < count && i < 12; ++i) {
            uintptr_t entry = 0;
            if (!memory.Read(begin + i * 16, entry) || entry == 0) continue;
            std::string name = ReadClassName(memory, entry);
            Line("   [%llu] 0x%016llX %s", static_cast<unsigned long long>(i),
                 static_cast<unsigned long long>(entry),
                 name.empty() ? "(not an instance)" : name.c_str());
        }
    }

    if (!found) Line("children: no matching field");
}

// Tries every plausible field offset for the Instance name (Roblox string).
void TryName(const Rbx::Memory& memory, uintptr_t instance) {
    bool found = false;

    for (size_t offset = 0x30; offset <= 0x120; offset += 8) {
        uintptr_t stringObject = 0;
        if (!memory.Read(instance + offset, stringObject) || stringObject == 0) continue;

        std::string text = ReadRbxString(memory, stringObject);
        if (text.empty() || text.size() > 64) continue;

        found = true;
        Line("name +0x%zX: \"%s\"", offset, text.c_str());
    }

    if (!found) Line("name: no matching field");
}

// Locates the FakeDataModel instance for a known DataModel: the real DataModel
// is stored at FakeDataModel + 0x1B8, and the FakeDataModel itself is held by a
// static pointer in the image.
void FindFakeDataModel(const Rbx::Memory& memory, uintptr_t dataModel,
                       uintptr_t imageBase, size_t imageSize) {
    SYSTEM_INFO sys{};
    GetSystemInfo(&sys);

    uintptr_t address = reinterpret_cast<uintptr_t>(sys.lpMinimumApplicationAddress);
    const uintptr_t maxAddress =
        reinterpret_cast<uintptr_t>(sys.lpMaximumApplicationAddress);

    std::vector<uint8_t> buffer(1024 * 1024);
    std::vector<uintptr_t> refs;

    while (address < maxAddress) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQueryEx(memory.Handle(), reinterpret_cast<LPCVOID>(address), &info,
                           sizeof(info)) == 0)
            break;

        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
        const size_t    regionSize = info.RegionSize;
        const bool readable = info.State == MEM_COMMIT &&
                              (info.Protect == PAGE_READONLY || info.Protect == PAGE_READWRITE ||
                               info.Protect == PAGE_WRITECOPY ||
                               info.Protect == PAGE_EXECUTE_READ ||
                               info.Protect == PAGE_EXECUTE_READWRITE ||
                               info.Protect == PAGE_EXECUTE_WRITECOPY);

        if (readable && regionSize <= 256ull * 1024 * 1024) {
            for (size_t offset = 0; offset < regionSize; offset += buffer.size()) {
                const size_t chunk = (std::min)(buffer.size(), regionSize - offset);
                if (!memory.Read(regionBase + offset, buffer.data(), chunk)) continue;
                for (size_t i = 0; i + 8 <= chunk; i += 8) {
                    uintptr_t candidate = 0;
                    memcpy(&candidate, buffer.data() + i, sizeof(candidate));
                    if (candidate == dataModel && refs.size() < 20000)
                        refs.push_back(regionBase + offset + i);
                }
            }
        }

        address = regionBase + regionSize;
    }

    Line("datamodel refs: %zu", refs.size());

    uintptr_t fakeDataModel = 0;
    for (uintptr_t ref : refs) {
        const uintptr_t candidate = ref - 0x1B8;
        if (ReadClassName(memory, candidate) == "DataModel") {
            fakeDataModel = candidate;
            Line("fake datamodel: 0x%016llX (slot 0x%016llX)",
                 static_cast<unsigned long long>(candidate),
                 static_cast<unsigned long long>(ref));
            break;
        }
    }

    if (fakeDataModel == 0) {
        Line("fake datamodel: not found");
        return;
    }

    Rbx::Scanner scanner(memory, imageBase, imageSize);

    std::string bytes;
    for (int i = 0; i < 8; ++i) {
        char part[8] = {};
        snprintf(part, sizeof(part), "%02X ", static_cast<unsigned>(
                                               (fakeDataModel >> (i * 8)) & 0xFF));
        bytes += part;
    }

    auto pattern = Rbx::Pattern::Parse(bytes);
    if (!pattern) {
        Line("static slot: pattern build failed");
        return;
    }

    auto slots = scanner.FindAll(*pattern, 8);
    if (slots.empty()) {
        Line("static slot: not found in image");
        return;
    }
    for (uintptr_t found : slots) {
        Line("static slot: 0x%016llX (rva 0x%llX)", static_cast<unsigned long long>(found),
             static_cast<unsigned long long>(found - imageBase));
    }
}

// ── 0.749 instance layout (discovered with this tool) ───────────────────────
constexpr uintptr_t kOffsetName       = 0x68;
constexpr uintptr_t kOffsetChildren   = 0x70;
constexpr uintptr_t kOffsetParent     = 0x60;
constexpr uintptr_t kOffsetDescriptor = 0x18;

std::string ReadName(const Rbx::Memory& memory, uintptr_t instance) {
    uintptr_t stringObject = 0;
    if (!memory.Read(instance + kOffsetName, stringObject) || stringObject == 0) return {};
    return ReadRbxString(memory, stringObject);
}

std::vector<uintptr_t> ReadChildren(const Rbx::Memory& memory, uintptr_t instance) {
    std::vector<uintptr_t> children;

    uintptr_t container = 0;
    if (!memory.Read(instance + kOffsetChildren, container) || container == 0) return children;

    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (!memory.Read(container, begin) || !memory.Read(container + 8, end)) return children;
    if (begin == 0 || end <= begin) return children;

    const uintptr_t count = (end - begin) / 16;
    if (count > 4096) return children;

    children.reserve(count);
    for (uintptr_t i = 0; i < count; ++i) {
        uintptr_t child = 0;
        if (!memory.Read(begin + i * 16, child) || child == 0) continue;
        children.push_back(child);
    }
    return children;
}

void PrintTree(const Rbx::Memory& memory, uintptr_t instance, int depth, int maxDepth) {
    std::string name = ReadName(memory, instance);
    std::string className = ReadClassName(memory, instance);

    std::string indent(static_cast<size_t>(depth) * 2, ' ');
    Line("%s%s%s", indent.c_str(), name.empty() ? "?" : name.c_str(),
         className.empty() ? "" : (" [" + className + "]").c_str());

    if (depth >= maxDepth) return;

    auto children = ReadChildren(memory, instance);
    for (uintptr_t child : children) {
        if (ReadClassName(memory, child).empty()) continue;
        PrintTree(memory, child, depth + 1, maxDepth);
    }
}

// Walks up the parent chain until a DataModel is reached.
uintptr_t ClimbToDataModel(const Rbx::Memory& memory, uintptr_t instance) {
    for (int depth = 0; depth < 12 && instance != 0; ++depth) {
        if (ReadClassName(memory, instance) == "DataModel") return instance;

        uintptr_t parent = 0;
        if (!memory.Read(instance + kOffsetParent, parent)) return 0;
        instance = parent;
    }
    return 0;
}

// Finds the live DataModel: the Roblox log records a service pointer at startup,
// and the DataModel job wrapper sits 0x1F0 bytes below the embedded DataModel.
uintptr_t ResolveDataModel(const Rbx::Memory& memory) {
    wchar_t local[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) == 0) return 0;

    std::filesystem::path dir = std::filesystem::path(local) / L"Roblox" / L"logs";
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return 0;

    std::filesystem::path newest;
    std::filesystem::file_time_type newestTime{};
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec) || entry.path().extension() != L".log") continue;
        auto time = entry.last_write_time(ec);
        if (newest.empty() || time > newestTime) {
            newest = entry.path();
            newestTime = time;
        }
    }
    if (newest.empty()) return 0;

    std::ifstream file(newest);
    if (!file.is_open()) return 0;

    uintptr_t serviceSeed = 0;
    uintptr_t jobSeed = 0;
    std::string line;
    while (std::getline(file, line)) {
        auto grab = [&](const char* key, uintptr_t& out) {
            size_t pos = line.find(key);
            if (pos == std::string::npos) return;
            pos += strlen(key);
            size_t end = pos;
            while (end < line.size() && isxdigit(static_cast<unsigned char>(line[end]))) ++end;
            if (end == pos) return;
            out = static_cast<uintptr_t>(strtoull(line.substr(pos, end - pos).c_str(), nullptr, 16));
        };
        grab("this=0x", serviceSeed);
        grab("dm=0x", jobSeed);
    }

    if (serviceSeed) {
        uintptr_t dataModel = ClimbToDataModel(memory, serviceSeed);
        if (dataModel) return dataModel;
    }

    if (jobSeed) {
        for (uintptr_t delta : { uintptr_t{ 0x1F0 }, uintptr_t{ 0 }, uintptr_t{ 0x190 } }) {
            if (ReadClassName(memory, jobSeed + delta) == "DataModel") return jobSeed + delta;
        }
    }

    return 0;
}

uintptr_t FindChildByName(const Rbx::Memory& memory, uintptr_t parent,
                          const std::string& name) {
    for (uintptr_t child : ReadChildren(memory, parent)) {
        if (ReadName(memory, child) == name) return child;
    }
    return 0;
}

// Walks a name chain starting at the resolved DataModel and prints every hop.
void PrintPath(const Rbx::Memory& memory, const std::vector<std::string>& names) {
    uintptr_t current = ResolveDataModel(memory);
    if (current == 0) {
        Line("path: DataModel not resolved");
        return;
    }

    Line("path start: 0x%016llX \"%s\" [%s]",
         static_cast<unsigned long long>(current), ReadName(memory, current).c_str(),
         ReadClassName(memory, current).c_str());

    for (const std::string& name : names) {
        uintptr_t next = FindChildByName(memory, current, name);
        if (next == 0) {
            Line("path: \"%s\" not found under 0x%016llX", name.c_str(),
                 static_cast<unsigned long long>(current));
            return;
        }
        current = next;
        Line("  -> %-14s 0x%016llX [%s]", name.c_str(),
             static_cast<unsigned long long>(current),
             ReadClassName(memory, current).c_str());
    }
}

// ── Execution path ───────────────────────────────────────────────────────────

HWND FindGameWindow(DWORD pid) {
    struct Search {
        DWORD pid;
        HWND  window;
    } search{pid, nullptr};

    EnumWindows([](HWND window, LPARAM param) -> BOOL {
        auto* state = reinterpret_cast<Search*>(param);

        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner != state->pid || !IsWindowVisible(window)) return TRUE;

        RECT client{};
        if (!GetClientRect(window, &client)) return TRUE;
        if (client.right - client.left < 200 || client.bottom - client.top < 200) return TRUE;

        state->window = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));

    return search.window;
}

void SendEscape(HWND window) {
    HWND previous = GetForegroundWindow();
    SetForegroundWindow(window);
    Sleep(120);

    const BYTE scan = static_cast<BYTE>(MapVirtualKeyW(VK_ESCAPE, 0));
    keybd_event(VK_ESCAPE, scan, KEYEVENTF_SCANCODE, 0);
    keybd_event(VK_ESCAPE, scan, KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP, 0);

    Sleep(120);
    if (previous != nullptr && previous != window) SetForegroundWindow(previous);
}

std::string ReadTextFile(const std::string& path, std::string& error) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file.is_open()) {
        error = "cannot open " + path;
        return {};
    }
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (text.empty()) error = "payload file is empty";
    return text;
}

// A module only carries a bytecode holder once the client has actually loaded
// it; the template under StarterPlayerScripts may still be untouched.
bool HasBytecode(const Rbx::Memory& memory, uintptr_t module, const Rbx::ScriptLayout& layout) {
    uintptr_t holder = 0;
    return module != 0 && memory.Read(module + layout.embedded, holder) && holder != 0;
}

// Prefers the live copy under Players/<player>/PlayerScripts, falling back to
// the StarterPlayerScripts template when no player is loaded yet.
uintptr_t FindPlayerModule(const Rbx::Memory& memory, uintptr_t dataModel,
                           const Rbx::ScriptLayout& layout) {
    const uintptr_t players = FindChildByName(memory, dataModel, "Players");
    for (uintptr_t player : ReadChildren(memory, players)) {
        const uintptr_t scripts = FindChildByName(memory, player, "PlayerScripts");
        const uintptr_t module = FindChildByName(memory, scripts, "PlayerModule");
        if (HasBytecode(memory, module, layout)) return module;
    }

    const uintptr_t starterPlayer = FindChildByName(memory, dataModel, "StarterPlayer");
    const uintptr_t scripts = FindChildByName(memory, starterPlayer, "StarterPlayerScripts");
    return FindChildByName(memory, scripts, "PlayerModule");
}

// Replaces VRNavigation's bytecode, retargets PlayerListManager at it and sends
// ESC so the player list module reloads. Everything is restored afterwards.
bool ExecutePayload(const Rbx::Memory& memory, const Options& options,
                    const Rbx::ScriptLayout& layout, uintptr_t thisOffset,
                    const std::string& source) {
    Rbx::CompiledBytecode compiled = Rbx::CompileChunk(source);
    if (!compiled.Ok()) {
        Line("compile: %s", compiled.error.c_str());
        return false;
    }
    Line("compile: ok (raw %zu bytes, packed %zu bytes)", compiled.rawSize,
         compiled.payload.size());

    const uintptr_t dataModel = ResolveDataModel(memory);
    if (dataModel == 0) {
        Line("exec: DataModel not resolved");
        return false;
    }

    const uintptr_t playerModule = FindPlayerModule(memory, dataModel, layout);
    uintptr_t controlModule = playerModule ? FindChildByName(memory, playerModule, "ControlModule") : 0;
    uintptr_t navigation = controlModule ? FindChildByName(memory, controlModule, "VRNavigation") : 0;

    uintptr_t coreGui = FindChildByName(memory, dataModel, "CoreGui");
    uintptr_t robloxGui = coreGui ? FindChildByName(memory, coreGui, "RobloxGui") : 0;
    uintptr_t modules = robloxGui ? FindChildByName(memory, robloxGui, "Modules") : 0;
    uintptr_t playerList = modules ? FindChildByName(memory, modules, "PlayerList") : 0;
    uintptr_t playerListManager = playerList ? FindChildByName(memory, playerList, "PlayerListManager") : 0;

    Line("targets: PlayerModule 0x%016llX  VRNavigation 0x%016llX  PlayerListManager 0x%016llX",
         static_cast<unsigned long long>(playerModule),
         static_cast<unsigned long long>(navigation),
         static_cast<unsigned long long>(playerListManager));
    if (navigation == 0 || playerListManager == 0) {
        Line("exec: target modules not found (are you in a game?)");
        return false;
    }
    if (!HasBytecode(memory, navigation, layout)) {
        Line("exec: VRNavigation has no bytecode holder yet (join a game and wait for it to load)");
        return false;
    }


    uintptr_t originalThis = 0;
    if (!memory.Read(playerListManager + thisOffset, originalThis)) {
        Line("exec: cannot read PlayerListManager+0x8");
        return false;
    }

    Rbx::ModuleBytecodeBackup backup;
    std::string error;
    if (!Rbx::ReplaceModuleBytecode(memory, navigation, layout, compiled.payload,
                                    backup, error)) {
        Line("exec: %s", error.c_str());
        return false;
    }
    Line("bytecode: holder 0x%016llX data 0x%016llX -> 0x%016llX",
         static_cast<unsigned long long>(backup.holder),
         static_cast<unsigned long long>(backup.data),
         static_cast<unsigned long long>(backup.remote));

    if (!memory.Write(playerListManager + thisOffset, navigation)) {
        Line("exec: cannot retarget PlayerListManager");
        Rbx::RestoreModuleBytecode(memory, backup, error);
        return false;
    }

    if (options.noTrigger) {
        Line("trigger: skipped (--no-trigger); press ESC in the game yourself");
    } else {
        HWND window = FindGameWindow(options.pid);
        if (window == nullptr) {
            Line("trigger: game window not found");
        } else {
            Line("trigger: ESC -> 0x%016llX", static_cast<unsigned long long>(
                                                reinterpret_cast<uintptr_t>(window)));
            SendEscape(window);
        }
    }

    Sleep(1500);
    memory.Write(playerListManager + thisOffset, originalThis);
    Sleep(400);

    if (!Rbx::RestoreModuleBytecode(memory, backup, error)) {
        Line("restore: %s", error.c_str());
        return false;
    }
    Line("restore: done (open the developer console with F9 for the output)");
    return true;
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
    options.pid = pid;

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

    if (options.logSeed) PrintLogSeeds();

    if (options.inspectSize > 0) {
        Line("inspect 0x%016llX (%zu bytes):",
             static_cast<unsigned long long>(options.inspectAddress), options.inspectSize);
        Inspect(memory, options.inspectAddress, options.inspectSize, module.base, module.size);
    }

    if (options.hasFindRef) {
        Line("findref 0x%016llX:", static_cast<unsigned long long>(options.findRef));
        FindRefs(memory, options.findRef);
    }

    if (options.childrenOf != 0) {
        Line("children of 0x%016llX:", static_cast<unsigned long long>(options.childrenOf));
        TryChildren(memory, options.childrenOf);
    }

    if (options.nameOf != 0) {
        Line("name of 0x%016llX:", static_cast<unsigned long long>(options.nameOf));
        TryName(memory, options.nameOf);
    }

    if (options.fakeDataModelOf != 0) {
        Line("fakedm for 0x%016llX:", static_cast<unsigned long long>(options.fakeDataModelOf));
        FindFakeDataModel(memory, options.fakeDataModelOf, module.base, module.size);
    }

    if (options.resolve) {
        uintptr_t dataModel = ResolveDataModel(memory);
        if (dataModel != 0) {
            Line("datamodel: 0x%016llX \"%s\" [%s]",
                 static_cast<unsigned long long>(dataModel),
                 ReadName(memory, dataModel).c_str(),
                 ReadClassName(memory, dataModel).c_str());
        } else {
            Line("datamodel: not resolved");
        }
    }

    if (options.exec) {
        std::string source = kDefaultPayload;
        if (!options.execPath.empty()) {
            std::string error;
            source = ReadTextFile(options.execPath, error);
            if (source.empty()) {
                Line("exec: %s", error.c_str());
                return 1;
            }
        }
        Line("exec: %s",
             options.execPath.empty() ? "(built-in payload)" : options.execPath.c_str());

        Rbx::ScriptLayout layout;
        uintptr_t thisOffset = 0x8;
        if (loaded) {
            if (auto value = store.Get(versionUtf8, "ModuleScriptEmbedded"))
                layout.embedded = static_cast<uintptr_t>(*value);
            if (auto value = store.Get(versionUtf8, "BytecodeBuffer"))
                layout.data = static_cast<uintptr_t>(*value);
            if (auto value = store.Get(versionUtf8, "BytecodeSize"))
                layout.size = static_cast<uintptr_t>(*value);
            if (auto value = store.Get(versionUtf8, "ModuleScriptThis"))
                thisOffset = static_cast<uintptr_t>(*value);
        }

        ExecutePayload(memory, options, layout, thisOffset, source);
    }

    if (!options.path.empty()) PrintPath(memory, options.path);

    if (options.treeOf != 0) {
        Line("tree of 0x%016llX (depth %d):",
             static_cast<unsigned long long>(options.treeOf), options.treeDepth);
        PrintTree(memory, options.treeOf, 0, options.treeDepth);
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
