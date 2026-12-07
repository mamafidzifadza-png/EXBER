#include "rbx/script.hpp"

#include <Windows.h>

#include "rbx/memory.hpp"

namespace Rbx {

bool ReplaceModuleBytecode(const Memory& memory, uintptr_t moduleScript,
                           const ScriptLayout& layout, const std::string& packed,
                           ModuleBytecodeBackup& backup, std::string& error) {
    error.clear();
    backup = {};

    if (moduleScript == 0 || packed.empty()) {
        error = "nothing to replace";
        return false;
    }

    uintptr_t holder = 0;
    if (!memory.Read(moduleScript + layout.embedded, holder) || holder == 0) {
        error = "module has no embedded bytecode yet";
        return false;
    }

    uintptr_t data = 0;
    uint64_t  size = 0;
    if (!memory.Read(holder + layout.data, data) || !memory.Read(holder + layout.size, size)) {
        error = "cannot read current bytecode fields";
        return false;
    }

    const uintptr_t remote = memory.Allocate(packed.size(), PAGE_READWRITE);
    if (remote == 0) {
        error = "VirtualAllocEx failed";
        return false;
    }
    if (!memory.Write(remote, packed.data(), packed.size())) {
        memory.Free(remote);
        error = "writing the new buffer failed";
        return false;
    }

    backup.module = moduleScript;
    backup.holder = holder;
    backup.data   = data;
    backup.size   = size;
    backup.remote = remote;
    backup.layout = layout;

    if (!memory.Write(holder + layout.data, remote) ||
        !memory.Write(holder + layout.size, static_cast<uint64_t>(packed.size()))) {
        error = "patching the holder failed";
        return false;
    }

    backup.active = true;
    return true;
}

bool RestoreModuleBytecode(const Memory& memory, const ModuleBytecodeBackup& backup,
                           std::string& error) {
    error.clear();
    if (!backup.active) {
        error = "nothing to restore";
        return false;
    }

    if (!memory.Write(backup.holder + backup.layout.data, backup.data) ||
        !memory.Write(backup.holder + backup.layout.size, backup.size)) {
        error = "restoring the holder failed";
        return false;
    }
    return true;
}

} // namespace Rbx
