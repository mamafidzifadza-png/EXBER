#include "rbx/instance.hpp"

#include "rbx/memory.hpp"

namespace Rbx {

std::string ReadString(const Memory& memory, uintptr_t stringObject) {
    if (stringObject == 0) return {};

    size_t length = 0;
    if (!memory.Read(stringObject + 0x10, length)) return {};
    if (length == 0 || length > 1024) return {};

    uintptr_t data = stringObject;
    if (length >= 16) {
        if (!memory.Read(stringObject, data) || data == 0) return {};
    }

    std::string text(length, '\0');
    if (!memory.Read(data, text.data(), length)) return {};

    for (char c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) return {};
    }
    return text;
}

Instance::Instance(const Memory* memory, uintptr_t address, InstanceLayout layout)
    : memory_(memory), address_(address), layout_(layout) {}

std::string Instance::Name() const {
    if (!Valid()) return {};

    uintptr_t stringObject = 0;
    if (!memory_->Read(address_ + layout_.name, stringObject) || stringObject == 0)
        return {};
    return ReadString(*memory_, stringObject);
}

std::string Instance::ClassName() const {
    if (!Valid()) return {};

    uintptr_t descriptor = 0;
    if (!memory_->Read(address_ + layout_.classDescriptor, descriptor) || descriptor == 0)
        return {};

    uintptr_t stringObject = 0;
    if (!memory_->Read(descriptor + 0x8, stringObject) || stringObject == 0) return {};
    return ReadString(*memory_, stringObject);
}

std::vector<Instance> Instance::Children() const {
    std::vector<Instance> children;
    if (!Valid()) return children;

    uintptr_t container = 0;
    if (!memory_->Read(address_ + layout_.children, container) || container == 0)
        return children;

    uintptr_t begin = 0;
    uintptr_t end   = 0;
    if (!memory_->Read(container, begin) || !memory_->Read(container + 8, end))
        return children;
    if (begin == 0 || end <= begin) return children;

    const uintptr_t count = (end - begin) / 16;
    if (count > 8192) return children;

    children.reserve(count);
    for (uintptr_t i = 0; i < count; ++i) {
        uintptr_t child = 0;
        if (!memory_->Read(begin + i * 16, child) || child == 0) continue;
        children.emplace_back(memory_, child, layout_);
    }
    return children;
}

Instance Instance::Parent() const {
    if (!Valid()) return {};

    uintptr_t parent = 0;
    if (!memory_->Read(address_ + layout_.parent, parent) || parent == 0) return {};
    return Instance(memory_, parent, layout_);
}

Instance Instance::FindFirstChild(const std::string& name) const {
    for (const Instance& child : Children()) {
        if (child.Name() == name) return child;
    }
    return {};
}

Instance Instance::FindFirstChildOfClass(const std::string& className) const {
    for (const Instance& child : Children()) {
        if (child.ClassName() == className) return child;
    }
    return {};
}

Instance Instance::FindFirstChildOfClassRecursive(const std::string& className,
                                                  int maxDepth) const {
    if (!Valid() || maxDepth < 0) return {};

    for (const Instance& child : Children()) {
        if (child.ClassName() == className) return child;
        if (Instance nested = child.FindFirstChildOfClassRecursive(className, maxDepth - 1))
            return nested;
    }
    return {};
}

std::string Instance::FullName() const {
    std::string name = Name();
    if (!Valid()) return name;

    Instance current = Parent();
    for (int depth = 0; depth < 64 && current.Valid(); ++depth) {
        if (current.ClassName() == "DataModel") break;
        std::string parentName = current.Name();
        if (!parentName.empty()) name = parentName + "." + name;
        current = current.Parent();
    }
    return name;
}

} // namespace Rbx
