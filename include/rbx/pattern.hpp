#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "rbx/memory.hpp"

namespace Rbx {

// AOB pattern with '?' / '??' wildcards, e.g. "48 8B 05 ? ? ? ? 48 85 C0".
struct Pattern {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask;   // 1 = compare, 0 = wildcard

    static std::optional<Pattern> Parse(const std::string& text);

    size_t Size() const { return bytes.size(); }
    bool   Empty() const { return bytes.empty(); }
};

// Scans a single readable region of a target process. The module's .text is the
// usual target; keep the region small enough that a failed read is cheap.
class Scanner {
public:
    Scanner(const Memory& memory, uintptr_t begin, size_t size)
        : memory_(memory), begin_(begin), size_(size) {}

    std::optional<uintptr_t> Find(const Pattern& pattern, size_t stride = 1) const;
    std::vector<uintptr_t>   FindAll(const Pattern& pattern, size_t limit = 16,
                                     size_t stride = 1) const;

    // Resolves a RIP-relative displacement: target = instr + instrLen + int32.
    std::optional<uintptr_t> ResolveRip(uintptr_t instr, size_t dispOffset,
                                        size_t instrLen) const;

private:
    const Memory& memory_;
    uintptr_t     begin_;
    size_t        size_;
};

} // namespace Rbx
