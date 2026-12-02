#include "rbx/datamodel.hpp"

#include <Windows.h>

#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "rbx/memory.hpp"

namespace Rbx {

namespace {

std::filesystem::path NewestLogFile() {
    wchar_t local[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) == 0) return {};

    std::filesystem::path dir = std::filesystem::path(local) / L"Roblox" / L"logs";
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return {};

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
    return newest;
}

bool ReadHexAfter(const std::string& line, const char* key, uintptr_t& out) {
    const size_t pos = line.find(key);
    if (pos == std::string::npos) return false;

    size_t start = pos + std::strlen(key);
    size_t end   = start;
    while (end < line.size()) {
        const char c = line[end];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                         (c >= 'A' && c <= 'F');
        if (!hex) break;
        ++end;
    }
    if (end == start) return false;

    out = static_cast<uintptr_t>(std::strtoull(line.substr(start, end - start).c_str(),
                                               nullptr, 16));
    return out != 0;
}

bool ClimbToDataModel(const Memory& memory, const InstanceLayout& layout, uintptr_t seed,
                      DataModelLocation& location) {
    Instance current(&memory, seed, layout);
    for (int depth = 0; depth < 16 && current.Valid(); ++depth) {
        if (current.ClassName() == "DataModel") {
            location.address = current.Address();
            location.source  = "service";
            return true;
        }
        current = current.Parent();
    }
    return false;
}

} // namespace

DataModelLocation LocateDataModel(const Memory& memory, const InstanceLayout& layout,
                                  uintptr_t dataModelFromJob) {
    DataModelLocation location;

    std::vector<uintptr_t> serviceSeeds;
    std::vector<uintptr_t> jobSeeds;

    const std::filesystem::path log = NewestLogFile();
    if (!log.empty()) {
        std::ifstream file(log);
        std::string line;
        while (std::getline(file, line)) {
            uintptr_t value = 0;
            if (ReadHexAfter(line, "this=0x", value)) serviceSeeds.push_back(value);
            if (ReadHexAfter(line, "dm=0x", value)) jobSeeds.push_back(value);
        }
    }

    // Services are children of the DataModel, so one parent hop is enough; the
    // loop tolerates a couple of wrappers in case the layout moves.
    for (auto seed = serviceSeeds.rbegin(); seed != serviceSeeds.rend(); ++seed) {
        if (ClimbToDataModel(memory, layout, *seed, location)) return location;
    }

    // The DataModelJob wrapper holds the real DataModel at a version-specific
    // offset. Try the recorded value plus a few neighbours.
    const uintptr_t deltas[] = { dataModelFromJob, 0x1E0, 0x1D0, 0x190, 0 };
    for (auto seed = jobSeeds.rbegin(); seed != jobSeeds.rend(); ++seed) {
        for (uintptr_t delta : deltas) {
            if (delta == 0 && dataModelFromJob != 0) continue;

            Instance candidate(&memory, *seed + delta, layout);
            if (candidate.ClassName() == "DataModel") {
                location.address = candidate.Address();
                location.job     = *seed;
                location.source  = "job";
                return location;
            }
        }
    }

    return location;
}

Instance FindDataModel(const Memory& memory, const InstanceLayout& layout,
                       uintptr_t dataModelFromJob) {
    DataModelLocation location = LocateDataModel(memory, layout, dataModelFromJob);
    if (location.address == 0) return {};
    return Instance(&memory, location.address, layout);
}

InstanceLayout LoadInstanceLayout(const OffsetStore& store, const std::string& version) {
    InstanceLayout layout;

    auto load = [&](const char* key, uintptr_t& target) {
        if (auto value = store.Get(version, key)) target = static_cast<uintptr_t>(*value);
    };

    load("InstanceName", layout.name);
    load("InstanceChildren", layout.children);
    load("InstanceParent", layout.parent);
    load("InstanceClassDescriptor", layout.classDescriptor);
    return layout;
}

} // namespace Rbx
