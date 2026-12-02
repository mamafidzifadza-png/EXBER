#pragma once
#include <cstdint>
#include <string>

#include "rbx/instance.hpp"
#include "rbx/offsets.hpp"

namespace Rbx {

class Memory;

// Roblox keeps the live DataModel reachable from the process log: the service
// provider line records the DataModel job and a service instance. Both are
// validated against the instance layout before being trusted.
struct DataModelLocation {
    uintptr_t address = 0;
    uintptr_t job     = 0;   // DataModelJob wrapper, useful for further offsets
    std::string source;      // "service", "job" or empty
};

DataModelLocation LocateDataModel(const Memory& memory, const InstanceLayout& layout,
                                  uintptr_t dataModelFromJob = 0x1F0);

// Convenience wrapper that returns a ready-to-walk Instance.
Instance FindDataModel(const Memory& memory, const InstanceLayout& layout,
                       uintptr_t dataModelFromJob = 0x1F0);

// Resolves the Instance layout for a Roblox version, falling back to the
// compiled-in 0.749 defaults when offsets.json has no bucket.
InstanceLayout LoadInstanceLayout(const OffsetStore& store, const std::string& version);

} // namespace Rbx
