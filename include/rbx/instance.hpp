#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Rbx {

class Memory;

// Field offsets inside a Roblox Instance. They change between Roblox builds, so
// callers resolve them from offsets.json and pass the result in; the defaults
// below are the 0.749 layout discovered with exber_probe.
struct InstanceLayout {
    uintptr_t name            = 0x68;
    uintptr_t children        = 0x70;
    uintptr_t parent          = 0x60;
    uintptr_t classDescriptor = 0x18;
};

// Reads a Roblox std::string (size at +0x10, heap data when size >= 16).
std::string ReadString(const Memory& memory, uintptr_t stringObject);

// Thin view over one Instance in the target process. Copyable and cheap: it
// holds a pointer to the Memory wrapper plus the instance address.
class Instance {
public:
    Instance() = default;
    Instance(const Memory* memory, uintptr_t address, InstanceLayout layout = {});

    bool      Valid() const { return memory_ != nullptr && address_ != 0; }
    uintptr_t Address() const { return address_; }
    explicit operator bool() const { return Valid(); }

    std::string Name() const;
    std::string ClassName() const;

    std::vector<Instance> Children() const;
    Instance              Parent() const;

    Instance FindFirstChild(const std::string& name) const;
    Instance FindFirstChildOfClass(const std::string& className) const;
    Instance FindFirstChildOfClassRecursive(const std::string& className,
                                            int maxDepth = 8) const;

    // "Workspace.Camera" style path, rooted at the DataModel.
    std::string FullName() const;

private:
    const Memory*  memory_  = nullptr;
    uintptr_t      address_ = 0;
    InstanceLayout layout_{};
};

} // namespace Rbx
