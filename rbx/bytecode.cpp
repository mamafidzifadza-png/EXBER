#include "rbx/bytecode.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Compiler.h"

namespace Rbx {

namespace {

constexpr uint32_t kPrime1 = 0x9E3779B1u;
constexpr uint32_t kPrime2 = 0x85EBCA77u;
constexpr uint32_t kPrime3 = 0xC2B2AE3Du;
constexpr uint32_t kPrime4 = 0x27D4EB2Fu;
constexpr uint32_t kPrime5 = 0x165667B1u;

constexpr uint32_t kRsbSeed = 42;
constexpr uint32_t kRsbMaskMultiplier = 41;
constexpr size_t   kZstdBlockSize = 128 * 1024;

uint32_t Rotl(uint32_t value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void WriteLe32(std::string& out, uint32_t value) {
    out.push_back(static_cast<char>(value & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
}

uint32_t Round32(uint32_t acc, uint32_t input) {
    acc += input * kPrime2;
    acc = Rotl(acc, 13);
    return acc * kPrime1;
}

// Same cursor rules as the bytecode serializer: little-endian words, LEB128.
struct Cursor {
    uint8_t* p = nullptr;
    uint8_t* end = nullptr;
    bool     bad = false;

    bool Byte(uint8_t& out) {
        if (bad || p + 1 > end) {
            bad = true;
            return false;
        }
        out = *p++;
        return true;
    }

    bool VarInt(uint32_t& out) {
        uint32_t value = 0;
        int shift = 0;
        for (;;) {
            uint8_t byte = 0;
            if (!Byte(byte)) return false;
            value |= static_cast<uint32_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) break;
            shift += 7;
            if (shift > 28) {
                bad = true;
                return false;
            }
        }
        out = value;
        return true;
    }

    bool Skip(size_t count) {
        if (bad || p + count > end) {
            bad = true;
            return false;
        }
        p += count;
        return true;
    }
};

// Walks one serialized prototype: 5 header bytes, type info, then the
// instruction block we came for. Everything after the instructions is left
// untouched, so constants and debug data need no parsing.
bool EncodeFunction(uint8_t* start, size_t size, std::string& error) {
    Cursor cursor{start, start + size};

    if (!cursor.Skip(5)) {
        error = "truncated function header";
        return false;
    }

    uint32_t typeInfoSize = 0;
    if (!cursor.VarInt(typeInfoSize) || !cursor.Skip(typeInfoSize)) {
        error = "truncated type info";
        return false;
    }

    uint32_t count = 0;
    if (!cursor.VarInt(count)) {
        error = "truncated instruction count";
        return false;
    }
    if (static_cast<size_t>(cursor.end - cursor.p) < static_cast<size_t>(count) * 4) {
        error = "truncated instruction block";
        return false;
    }

    uint8_t* code = cursor.p;

    // Pass 1: the stream must decode into known opcodes and end exactly at the
    // declared word count, otherwise this is not the blob we think it is.
    uint32_t index = 0;
    while (index < count) {
        uint32_t word = 0;
        std::memcpy(&word, code + static_cast<size_t>(index) * 4, sizeof(word));
        const uint32_t opcode = word & 0xFF;
        if (opcode >= LOP__COUNT) {
            error = "unknown opcode in instruction stream";
            return false;
        }
        index += static_cast<uint32_t>(Luau::getOpLength(static_cast<LuauOpcode>(opcode)));
    }
    if (index != count) {
        error = "instruction stream does not end on a boundary";
        return false;
    }

    // Pass 2: encode opcode bytes only, stepping over aux words.
    for (uint32_t i = 0; i < count;) {
        uint8_t* slot = code + static_cast<size_t>(i) * 4;
        const uint8_t opcode = *slot;
        i += static_cast<uint32_t>(Luau::getOpLength(static_cast<LuauOpcode>(opcode)));
        *slot = static_cast<uint8_t>(opcode * 227);
    }

    return true;
}

} // namespace

uint32_t Xxh32(const void* data, size_t size, uint32_t seed) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    const uint8_t* const end = p + size;

    uint32_t hash = 0;
    if (size >= 16) {
        uint32_t v1 = seed + kPrime1 + kPrime2;
        uint32_t v2 = seed + kPrime2;
        uint32_t v3 = seed;
        uint32_t v4 = seed - kPrime1;

        const uint8_t* const limit = end - 16;
        do {
            v1 = Round32(v1, ReadLe32(p)); p += 4;
            v2 = Round32(v2, ReadLe32(p)); p += 4;
            v3 = Round32(v3, ReadLe32(p)); p += 4;
            v4 = Round32(v4, ReadLe32(p)); p += 4;
        } while (p <= limit);

        hash = Rotl(v1, 1) + Rotl(v2, 7) + Rotl(v3, 12) + Rotl(v4, 18);
    } else {
        hash = seed + kPrime5;
    }

    hash += static_cast<uint32_t>(size);

    while (p + 4 <= end) {
        hash += ReadLe32(p) * kPrime3;
        hash = Rotl(hash, 17) * kPrime4;
        p += 4;
    }
    while (p < end) {
        hash += static_cast<uint32_t>(*p) * kPrime5;
        hash = Rotl(hash, 11) * kPrime1;
        ++p;
    }

    hash ^= hash >> 15;
    hash *= kPrime2;
    hash ^= hash >> 13;
    hash *= kPrime3;
    hash ^= hash >> 16;
    return hash;
}

bool EncodeOpcodes(std::string& bytecode, std::string& error) {
    error.clear();
    if (bytecode.size() < 8) {
        error = "bytecode too short";
        return false;
    }

    auto* data = reinterpret_cast<uint8_t*>(bytecode.data());
    if (data[0] != LBC_VERSION_TARGET) {
        error = "unexpected bytecode version " + std::to_string(data[0]);
        return false;
    }

    Cursor cursor{data + 2, data + bytecode.size()};

    uint32_t stringCount = 0;
    if (!cursor.VarInt(stringCount) || stringCount > (1u << 20)) {
        error = "malformed string table";
        return false;
    }
    for (uint32_t i = 0; i < stringCount; ++i) {
        uint32_t length = 0;
        if (!cursor.VarInt(length) || !cursor.Skip(length)) {
            error = "malformed string table entry";
            return false;
        }
    }

    // Userdata type mapping: (id, nameRef) pairs terminated by a zero id.
    for (;;) {
        uint8_t id = 0;
        if (!cursor.Byte(id)) {
            error = "malformed userdata mapping";
            return false;
        }
        if (id == 0) break;
        uint32_t nameRef = 0;
        if (!cursor.VarInt(nameRef)) {
            error = "malformed userdata mapping entry";
            return false;
        }
    }

    uint32_t functionCount = 0;
    if (!cursor.VarInt(functionCount) || functionCount > (1u << 20)) {
        error = "malformed function table";
        return false;
    }

    for (uint32_t i = 0; i < functionCount; ++i) {
        uint32_t functionSize = 0;
        if (!cursor.VarInt(functionSize)) {
            error = "malformed function size";
            return false;
        }
        uint8_t* start = cursor.p;
        if (!cursor.Skip(functionSize)) {
            error = "truncated function body";
            return false;
        }
        if (!EncodeFunction(start, functionSize, error)) return false;
    }

    uint32_t mainFunction = 0;
    if (!cursor.VarInt(mainFunction)) {
        error = "missing main function index";
        return false;
    }
    if (cursor.p != cursor.end) {
        error = "trailing bytes after main function index";
        return false;
    }
    if (mainFunction >= functionCount) {
        error = "main function index out of range";
        return false;
    }

    return true;
}

std::string PackRsb1(std::string_view payload) {
    // Minimal ZSTD frame: single segment, 4-byte content size, raw blocks.
    std::string frame;
    frame.reserve(payload.size() + 32);
    frame.append("\x28\xB5\x2F\xFD", 4);
    frame.push_back(static_cast<char>(0xA0));
    WriteLe32(frame, static_cast<uint32_t>(payload.size()));

    size_t offset = 0;
    if (payload.empty()) {
        frame.push_back(static_cast<char>(1)); // last, raw, length 0
        frame.push_back(0);
        frame.push_back(0);
    }
    while (offset < payload.size()) {
        const size_t chunk = (std::min)(kZstdBlockSize, payload.size() - offset);
        const bool last = offset + chunk == payload.size();
        const uint32_t header = (static_cast<uint32_t>(chunk) << 3) | (last ? 1u : 0u);
        frame.push_back(static_cast<char>(header & 0xFF));
        frame.push_back(static_cast<char>((header >> 8) & 0xFF));
        frame.push_back(static_cast<char>((header >> 16) & 0xFF));
        frame.append(payload.data() + offset, chunk);
        offset += chunk;
    }

    std::string buffer = "RSB1";
    WriteLe32(buffer, static_cast<uint32_t>(payload.size()));
    buffer += frame;

    const uint32_t key = Xxh32(buffer.data(), buffer.size(), kRsbSeed);
    for (size_t i = 0; i < buffer.size(); ++i) {
        const uint32_t mask = ((key >> ((i % 4) * 8)) & 0xFF) +
                              static_cast<uint32_t>(i) * kRsbMaskMultiplier;
        buffer[i] = static_cast<char>(static_cast<uint8_t>(buffer[i]) ^
                                      static_cast<uint8_t>(mask));
    }
    return buffer;
}

bool UnpackRsb1(std::string_view blob, std::string& out) {
    out.clear();
    if (blob.size() < 16) return false;

    uint8_t keyBytes[4] = {};
    for (size_t i = 0; i < 4; ++i) {
        const uint8_t masked = static_cast<uint8_t>(blob[i]);
        keyBytes[i] = static_cast<uint8_t>(
            (masked ^ static_cast<uint8_t>("RSB1"[i])) - i * kRsbMaskMultiplier);
    }

    std::string plain(blob);
    for (size_t i = 0; i < plain.size(); ++i) {
        const uint32_t mask = static_cast<uint32_t>(keyBytes[i % 4]) +
                              static_cast<uint32_t>(i) * kRsbMaskMultiplier;
        plain[i] = static_cast<char>(static_cast<uint8_t>(plain[i]) ^
                                     static_cast<uint8_t>(mask));
    }

    const uint32_t key = ReadLe32(keyBytes);
    if (Xxh32(plain.data(), plain.size(), kRsbSeed) != key) return false;

    const auto* p = reinterpret_cast<const uint8_t*>(plain.data());
    const uint8_t* const end = p + plain.size();
    if (end - p < 13 || ReadLe32(p) != 0x31425352u) return false; // "RSB1"
    const uint32_t declared = ReadLe32(p + 4);
    p += 8;

    if (ReadLe32(p) != 0xFD2FB528u) return false; // ZSTD frame magic
    p += 4;

    const uint8_t descriptor = *p++;
    if (descriptor != 0xA0) return false; // our own writer's framing only
    if (end - p < 4) return false;
    p += 4; // content size, mirrored by the RSB1 header above

    while (p + 3 <= end) {
        const uint32_t header = static_cast<uint32_t>(p[0]) |
                                (static_cast<uint32_t>(p[1]) << 8) |
                                (static_cast<uint32_t>(p[2]) << 16);
        p += 3;
        const bool     last = (header & 1) != 0;
        const uint32_t type = (header >> 1) & 3;
        const uint32_t length = header >> 3;
        if (type != 0) return false; // we only emit raw blocks
        if (static_cast<size_t>(end - p) < length) return false;
        out.append(reinterpret_cast<const char*>(p), length);
        p += length;
        if (last) break;
    }

    return out.size() == declared;
}

bool CompileLuau(const std::string& source, std::string& bytecode, std::string& error) {
    error.clear();
    bytecode.clear();

    Luau::CompileOptions options;
    options.optimizationLevel = 1;
    options.debugLevel = 1;

    bytecode = Luau::compile(source, options);
    if (bytecode.empty()) {
        error = "compiler returned no output";
        return false;
    }
    if (bytecode[0] == '\0') {
        error = bytecode.substr(1);
        if (error.empty()) error = "compile error";
        bytecode.clear();
        return false;
    }

    return EncodeOpcodes(bytecode, error);
}

CompiledBytecode CompileChunk(const std::string& source) {
    CompiledBytecode result;

    std::string bytecode;
    if (!CompileLuau(source, bytecode, result.error)) return result;

    result.rawSize = bytecode.size();
    result.payload = PackRsb1(bytecode);
    if (result.payload.empty()) result.error = "container packing failed";
    return result;
}

} // namespace Rbx
