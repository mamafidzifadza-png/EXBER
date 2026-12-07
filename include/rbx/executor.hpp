#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>

#include "rbx/instance.hpp"
#include "rbx/script.hpp"

namespace Rbx {

class Memory;

// Everything the execute pipeline needs that is version specific. The caller
// resolves it from offsets.json plus the DataModel it already located.
struct ExecConfig {
    uintptr_t      dataModel = 0;
    DWORD          pid       = 0; // client process, used to find the ESC target window
    InstanceLayout instances{};
    ScriptLayout   scripts{};
    uintptr_t      thisOffset = 0x8;
    bool           trigger    = true;
    DWORD          holdMs     = 12000; // patch window when no trigger is sent
};

struct ExecTargets {
    uintptr_t playerModule      = 0;
    uintptr_t navigation        = 0;
    uintptr_t playerListManager = 0;

    bool Complete() const { return navigation != 0 && playerListManager != 0; }
};

struct ExecOutcome {
    bool        ok = false;
    std::string error;
    size_t      rawSize    = 0; // Luau blob before container packing
    size_t      packedSize = 0; // bytes written into the client
    uintptr_t   remote     = 0; // buffer holding the new bytecode
    ExecTargets targets;
};

// Read-only. True once a module carries an embedded bytecode holder.
bool HasBytecodeHolder(const Memory& memory, uintptr_t module, const ScriptLayout& layout);

// Read-only resolution of the modules the trigger swaps between.
ExecTargets FindExecTargets(const Memory& memory, const ExecConfig& config);

// Compiles `source` with the vendored Luau 749 compiler, encodes the opcodes,
// packs the RSB1 container, writes it into VRNavigation's bytecode holder and
// reloads that module through the player list trigger. The client is left with
// its original identity and bytecode when this returns.
ExecOutcome ExecuteSource(const Memory& memory, const ExecConfig& config,
                          const std::string& source);

} // namespace Rbx
