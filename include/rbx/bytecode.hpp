#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace Rbx {

// Luau bytecode as Roblox 0.749 stores it on a ModuleScript:
//   Luau blob (version 14, opcode-encoded) -> "RSB1" stream (masked header + ZSTD).
struct CompiledBytecode {
    std::string payload;     // compressed, ready to be written into the client
    size_t      rawSize = 0; // size before compression, for diagnostics
    std::string error;

    bool Ok() const { return error.empty() && !payload.empty(); }
};

// Compiles a chunk with the vendored Luau 749 compiler and applies Roblox's
// opcode transform, leaving the Luau blob unpacked. Used by the self test to
// dump a blob that tools/verify_encode.py can check independently.
bool CompileLuau(const std::string& source, std::string& bytecode, std::string& error);

// Compiles a chunk with the vendored Luau 749 compiler, applies Roblox's opcode
// transform and wraps the result in the RSB1 container.
CompiledBytecode CompileChunk(const std::string& source);

// In-place `opcode * 227` transform over a serialized Luau blob. Walks the
// instruction stream with getOpLength so aux words are left alone, and aborts
// when the blob does not parse cleanly, so we never write garbage into Roblox.
bool EncodeOpcodes(std::string& bytecode, std::string& error);

std::string PackRsb1(std::string_view payload);
bool        UnpackRsb1(std::string_view blob, std::string& out);

uint32_t Xxh32(const void* data, size_t size, uint32_t seed);

} // namespace Rbx
