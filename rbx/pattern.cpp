#include "rbx/pattern.hpp"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace Rbx {

namespace {

int HexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

constexpr size_t kChunkSize = 1u << 20;   // 1 MiB

// Reads whole regions instead of blind 1 MiB windows: a PE image has gaps that
// are not readable, and a single failed page would make ReadProcessMemory fail
// for the entire window.
std::vector<uintptr_t> ScanRegions(const Memory& memory, uintptr_t begin, size_t size,
                                   const Pattern& pattern, size_t stride, size_t limit) {
    std::vector<uintptr_t> results;
    if (pattern.Empty() || size == 0 || limit == 0) return results;

    HANDLE process = memory.Handle();
    if (!process) return results;
    if (stride == 0) stride = 1;

    const size_t    patternSize = pattern.Size();
    const size_t    overlap     = patternSize - 1;
    const uintptr_t end         = begin + size;

    std::vector<uint8_t> buffer(kChunkSize + overlap);

    uintptr_t cursor = begin;
    while (cursor < end && results.size() < limit) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQueryEx(process, reinterpret_cast<LPCVOID>(cursor), &info,
                           sizeof(info)) != sizeof(info)) {
            break;
        }

        uintptr_t regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
        uintptr_t regionEnd  = regionBase + info.RegionSize;
        if (regionEnd <= cursor) break;

        bool readable = info.State == MEM_COMMIT &&
                        !(info.Protect & PAGE_NOACCESS) &&
                        !(info.Protect & PAGE_GUARD);

        if (readable) {
            uintptr_t regionLimit = (std::min)(regionEnd, end);
            for (uintptr_t chunk = cursor; chunk < regionLimit && results.size() < limit;
                 chunk += kChunkSize) {
                size_t want = static_cast<size_t>(regionLimit - chunk);
                if (want > kChunkSize + overlap) want = kChunkSize + overlap;
                if (want < patternSize) break;

                if (!memory.Read(chunk, buffer.data(), want)) continue;

                size_t count = want - patternSize + 1;
                for (size_t i = 0; i < count && results.size() < limit; i += stride) {
                    bool match = true;
                    for (size_t j = 0; j < patternSize; ++j) {
                        if (pattern.mask[j] && buffer[i + j] != pattern.bytes[j]) {
                            match = false;
                            break;
                        }
                    }
                    if (match) results.push_back(chunk + i);
                }
            }
        }

        cursor = regionEnd;
    }

    return results;
}

} // namespace

std::optional<Pattern> Pattern::Parse(const std::string& text) {
    Pattern pattern;

    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i >= text.size()) break;

        size_t start = i;
        while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        std::string token = text.substr(start, i - start);

        if (token == "?" || token == "??") {
            pattern.bytes.push_back(0x00);
            pattern.mask.push_back(0x00);
            continue;
        }

        if (token.size() != 2) return std::nullopt;
        int high = HexNibble(token[0]);
        int low  = HexNibble(token[1]);
        if (high < 0 || low < 0) return std::nullopt;

        pattern.bytes.push_back(static_cast<uint8_t>((high << 4) | low));
        pattern.mask.push_back(0x01);
    }

    if (pattern.bytes.empty()) return std::nullopt;
    return pattern;
}

std::optional<uintptr_t> Scanner::Find(const Pattern& pattern, size_t stride) const {
    if (pattern.Empty() || size_ == 0) return std::nullopt;
    auto results = ScanRegions(memory_, begin_, size_, pattern, stride, 1);
    if (results.empty()) return std::nullopt;
    return results.front();
}

std::vector<uintptr_t> Scanner::FindAll(const Pattern& pattern, size_t limit,
                                        size_t stride) const {
    return ScanRegions(memory_, begin_, size_, pattern, stride, limit);
}

std::optional<uintptr_t> Scanner::ResolveRip(uintptr_t instr, size_t dispOffset,
                                             size_t instrLen) const {
    int32_t displacement = 0;
    if (!memory_.Read(instr + dispOffset, displacement)) return std::nullopt;
    return instr + instrLen + static_cast<int64_t>(displacement);
}

} // namespace Rbx
