#include "rbx/pattern.hpp"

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
    if (stride == 0) stride = 1;

    const size_t patternSize = pattern.Size();
    if (patternSize > size_) return std::nullopt;

    const size_t overlap = patternSize - 1;
    std::vector<uint8_t> buffer(kChunkSize + overlap);

    for (size_t offset = 0; offset < size_;) {
        size_t want = (std::min)(kChunkSize + overlap, size_ - offset);
        if (want < patternSize) break;

        if (!memory_.Read(begin_ + offset, buffer.data(), want)) {
            offset += kChunkSize;
            continue;
        }

        size_t limit = want - patternSize + 1;
        for (size_t i = 0; i < limit; i += stride) {
            bool match = true;
            for (size_t j = 0; j < patternSize; ++j) {
                if (pattern.mask[j] && buffer[i + j] != pattern.bytes[j]) {
                    match = false;
                    break;
                }
            }
            if (match) return begin_ + offset + i;
        }

        if (want < kChunkSize + overlap) break;
        offset += kChunkSize;
    }

    return std::nullopt;
}

std::vector<uintptr_t> Scanner::FindAll(const Pattern& pattern, size_t limit,
                                        size_t stride) const {
    std::vector<uintptr_t> results;
    if (pattern.Empty() || size_ == 0 || limit == 0) return results;
    if (stride == 0) stride = 1;

    const size_t patternSize = pattern.Size();
    if (patternSize > size_) return results;

    const size_t overlap = patternSize - 1;
    std::vector<uint8_t> buffer(kChunkSize + overlap);

    for (size_t offset = 0; offset < size_ && results.size() < limit;) {
        size_t want = (std::min)(kChunkSize + overlap, size_ - offset);
        if (want < patternSize) break;

        if (!memory_.Read(begin_ + offset, buffer.data(), want)) {
            offset += kChunkSize;
            continue;
        }

        size_t limitInChunk = want - patternSize + 1;
        for (size_t i = 0; i < limitInChunk && results.size() < limit; i += stride) {
            bool match = true;
            for (size_t j = 0; j < patternSize; ++j) {
                if (pattern.mask[j] && buffer[i + j] != pattern.bytes[j]) {
                    match = false;
                    break;
                }
            }
            if (match) results.push_back(begin_ + offset + i);
        }

        if (want < kChunkSize + overlap) break;
        offset += kChunkSize;
    }

    return results;
}

std::optional<uintptr_t> Scanner::ResolveRip(uintptr_t instr, size_t dispOffset,
                                             size_t instrLen) const {
    int32_t displacement = 0;
    if (!memory_.Read(instr + dispOffset, displacement)) return std::nullopt;
    return instr + instrLen + static_cast<int64_t>(displacement);
}

} // namespace Rbx
