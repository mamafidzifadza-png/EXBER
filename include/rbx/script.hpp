#pragma once
#include <cstdint>
#include <string>

namespace Rbx {

class Memory;

// Field offsets inside a ModuleScript and its embedded-bytecode holder.
// Discovered on 0.749 with exber_probe; callers resolve them from offsets.json.
struct ScriptLayout {
    uintptr_t embedded = 0x120; // ModuleScript -> holder
    uintptr_t data     = 0x18;  // holder -> compressed buffer
    uintptr_t size     = 0x28;  // holder -> compressed buffer length
};

struct ModuleBytecodeBackup {
    uintptr_t    module = 0;
    uintptr_t    holder = 0;
    uintptr_t    data   = 0;
    uint64_t     size   = 0;
    uintptr_t    remote = 0;
    ScriptLayout layout;
    bool         active = false;
};

// Points the module's embedded bytecode at a freshly allocated buffer. The old
// pointer and length are kept in `backup` so the client can be restored.
bool ReplaceModuleBytecode(const Memory& memory, uintptr_t moduleScript,
                           const ScriptLayout& layout, const std::string& packed,
                           ModuleBytecodeBackup& backup, std::string& error);

bool RestoreModuleBytecode(const Memory& memory, const ModuleBytecodeBackup& backup,
                           std::string& error);

} // namespace Rbx
