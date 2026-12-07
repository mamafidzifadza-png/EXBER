#include "rbx/executor.hpp"

#include "rbx/bytecode.hpp"
#include "rbx/memory.hpp"

namespace Rbx {

namespace {

Instance At(const Memory& memory, uintptr_t address, const InstanceLayout& layout) {
    return Instance(&memory, address, layout);
}

struct WindowSearch {
    DWORD pid;
    HWND  window;
};

HWND FindGameWindow(DWORD pid) {
    WindowSearch search{pid, nullptr};

    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            auto* state = reinterpret_cast<WindowSearch*>(param);

            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (owner != state->pid || !IsWindowVisible(window)) return TRUE;

            RECT client{};
            if (!GetClientRect(window, &client)) return TRUE;
            if (client.right - client.left < 200 || client.bottom - client.top < 200) return TRUE;

            state->window = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));

    return search.window;
}

// Writing the holder alone changes nothing: the client keeps the module it has
// already loaded. The trigger points the player list module's identity at the
// target and opens the menu, which makes the client re-read the target module.
void SendEscape(HWND window) {
    HWND previous = GetForegroundWindow();
    SetForegroundWindow(window);
    Sleep(120);

    const BYTE scan = static_cast<BYTE>(MapVirtualKeyW(VK_ESCAPE, 0));
    keybd_event(VK_ESCAPE, scan, KEYEVENTF_SCANCODE, 0);
    keybd_event(VK_ESCAPE, scan, KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP, 0);

    Sleep(120);
    if (previous != nullptr && previous != window) SetForegroundWindow(previous);
}

// The StarterPlayerScripts template stays untouched until the client loads it,
// so a live copy under Players/<player>/PlayerScripts wins when one exists.
uintptr_t FindPlayerModule(const Memory& memory, const ExecConfig& config) {
    Instance dataModel = At(memory, config.dataModel, config.instances);

    for (const Instance& player : dataModel.FindFirstChild("Players").Children()) {
        Instance module = player.FindFirstChild("PlayerScripts").FindFirstChild("PlayerModule");
        if (HasBytecodeHolder(memory, module.Address(), config.scripts)) return module.Address();
    }

    return dataModel.FindFirstChild("StarterPlayer")
        .FindFirstChild("StarterPlayerScripts")
        .FindFirstChild("PlayerModule")
        .Address();
}

// Identity first, then bytecode, so a half-restored client never points at a
// buffer that is about to be replaced.
void Undo(const Memory& memory, const ExecConfig& config, const ExecTargets& targets,
          uintptr_t originalThis, const ModuleBytecodeBackup& backup, std::string& error) {
    memory.Write(targets.playerListManager + config.thisOffset, originalThis);

    std::string restoreError;
    if (!RestoreModuleBytecode(memory, backup, restoreError)) error = restoreError;
}

} // namespace

bool HasBytecodeHolder(const Memory& memory, uintptr_t module, const ScriptLayout& layout) {
    if (module == 0) return false;

    uintptr_t holder = 0;
    return memory.Read(module + layout.embedded, holder) && holder != 0;
}

ExecTargets FindExecTargets(const Memory& memory, const ExecConfig& config) {
    ExecTargets targets;
    if (config.dataModel == 0) return targets;

    targets.playerModule = FindPlayerModule(memory, config);
    if (targets.playerModule == 0) return targets;

    targets.navigation = At(memory, targets.playerModule, config.instances)
                             .FindFirstChild("ControlModule")
                             .FindFirstChild("VRNavigation")
                             .Address();

    targets.playerListManager = At(memory, config.dataModel, config.instances)
                                    .FindFirstChild("CoreGui")
                                    .FindFirstChild("RobloxGui")
                                    .FindFirstChild("Modules")
                                    .FindFirstChild("PlayerList")
                                    .FindFirstChild("PlayerListManager")
                                    .Address();

    return targets;
}

ExecOutcome ExecuteSource(const Memory& memory, const ExecConfig& config,
                          const std::string& source) {
    ExecOutcome outcome;

    CompiledBytecode compiled = CompileChunk(source);
    outcome.rawSize    = compiled.rawSize;
    outcome.packedSize = compiled.payload.size();
    if (!compiled.Ok()) {
        outcome.error = "compile: " + compiled.error;
        return outcome;
    }

    outcome.targets = FindExecTargets(memory, config);
    if (!outcome.targets.Complete()) {
        outcome.error = "VRNavigation atau PlayerListManager tidak ketemu - join game dulu";
        return outcome;
    }
    if (!HasBytecodeHolder(memory, outcome.targets.navigation, config.scripts)) {
        outcome.error =
            "VRNavigation belum punya holder bytecode - tunggu sampai game selesai loading";
        return outcome;
    }

    uintptr_t originalThis = 0;
    if (!memory.Read(outcome.targets.playerListManager + config.thisOffset, originalThis)) {
        outcome.error = "tidak bisa membaca identitas PlayerListManager";
        return outcome;
    }

    ModuleBytecodeBackup backup;
    if (!ReplaceModuleBytecode(memory, outcome.targets.navigation, config.scripts,
                               compiled.payload, backup, outcome.error)) {
        return outcome;
    }
    outcome.remote = backup.remote;

    if (!memory.Write(outcome.targets.playerListManager + config.thisOffset,
                      outcome.targets.navigation)) {
        outcome.error = "tidak bisa mengalihkan identitas PlayerListManager";
        Undo(memory, config, outcome.targets, originalThis, backup, outcome.error);
        return outcome;
    }

    if (config.trigger) {
        HWND window = FindGameWindow(config.pid);
        if (window == nullptr) {
            outcome.error = "window Roblox tidak ketemu, trigger ESC dibatalkan";
            Undo(memory, config, outcome.targets, originalThis, backup, outcome.error);
            return outcome;
        }
        SendEscape(window);
        Sleep(1500);
    } else {
        Sleep(config.holdMs);
    }

    std::string restoreError;
    Undo(memory, config, outcome.targets, originalThis, backup, restoreError);
    if (!restoreError.empty()) {
        outcome.error = "restore: " + restoreError;
        return outcome;
    }

    outcome.ok = true;
    return outcome;
}

} // namespace Rbx
