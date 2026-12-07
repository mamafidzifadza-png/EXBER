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

// The trigger key only reaches the client when its window really owns the
// foreground, so this polls instead of firing blind into whatever has focus.
bool FocusClientWindow(DWORD pid) {
    HWND window = FindGameWindow(pid);
    if (window == nullptr) return false;

    for (int attempt = 0; attempt < 100; ++attempt) {
        if (GetForegroundWindow() == window) return true;
        SetForegroundWindow(window);
        Sleep(20);
    }
    return false;
}

void SendKey(BYTE virtualKey) {
    const BYTE scan = static_cast<BYTE>(MapVirtualKeyW(virtualKey, 0));
    keybd_event(virtualKey, scan, KEYEVENTF_SCANCODE, 0);
    keybd_event(virtualKey, scan, KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP, 0);
}

// The client evaluates the player list module on the menu path, so opening that
// path is what makes it read the bytecode we just wrote. A module the client
// already required keeps its cached value, so the payload goes into a package
// under CorePackages._Index, which the client loads lazily and is therefore
// still cold when we write to it.
const std::vector<std::string>& DefaultPatchPath() {
    static const std::vector<std::string> path = {
        "CorePackages", "Packages", "_Index", "CollisionMatchers2D",
        "CollisionMatchers2D", "Jest",
    };
    return path;
}

uintptr_t ResolvePath(const Memory& memory, const InstanceLayout& layout, uintptr_t root,
                      const std::vector<std::string>& path) {
    Instance current = At(memory, root, layout);
    for (const std::string& step : path) {
        current = current.FindFirstChild(step);
        if (!current) return 0;
    }
    return current.Address();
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
    if (targets.playerModule != 0) {
        targets.navigation = At(memory, targets.playerModule, config.instances)
                                 .FindFirstChild("ControlModule")
                                 .FindFirstChild("VRNavigation")
                                 .Address();
    }

    targets.playerListManager = At(memory, config.dataModel, config.instances)
                                    .FindFirstChild("CoreGui")
                                    .FindFirstChild("RobloxGui")
                                    .FindFirstChild("Modules")
                                    .FindFirstChild("PlayerList")
                                    .FindFirstChild("PlayerListManager")
                                    .Address();

    const std::vector<std::string>& path =
        config.patchPath.empty() ? DefaultPatchPath() : config.patchPath;
    targets.module = ResolvePath(memory, config.instances, config.dataModel, path);
    if (targets.module == 0) targets.module = targets.navigation;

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
        outcome.error = "module target atau PlayerListManager tidak ketemu - join game dulu";
        return outcome;
    }
    if (!HasBytecodeHolder(memory, outcome.targets.module, config.scripts)) {
        outcome.error =
            "module target belum punya holder bytecode - tunggu sampai game selesai loading";
        return outcome;
    }

    uintptr_t originalThis = 0;
    if (!memory.Read(outcome.targets.playerListManager + config.thisOffset, originalThis)) {
        outcome.error = "tidak bisa membaca identitas PlayerListManager";
        return outcome;
    }

    ModuleBytecodeBackup backup;
    if (!ReplaceModuleBytecode(memory, outcome.targets.module, config.scripts,
                               compiled.payload, backup, outcome.error)) {
        return outcome;
    }
    outcome.remote = backup.remote;

    if (!memory.Write(outcome.targets.playerListManager + config.thisOffset,
                      outcome.targets.module)) {
        outcome.error = "tidak bisa mengalihkan identitas PlayerListManager";
        Undo(memory, config, outcome.targets, originalThis, backup, outcome.error);
        return outcome;
    }

    if (config.trigger) {
        HWND previous = GetForegroundWindow();
        HWND window   = FindGameWindow(config.pid);

        if (window == nullptr || !FocusClientWindow(config.pid)) {
            outcome.error = "window Roblox tidak bisa difokuskan, trigger dibatalkan";
            Undo(memory, config, outcome.targets, originalThis, backup, outcome.error);
            return outcome;
        }

        if (config.closeWindow) {
            SendMessageW(window, WM_CLOSE, 0, 0);
        } else {
            SendKey(static_cast<BYTE>(VK_ESCAPE));
        }
        Sleep(1500);
        if (previous != nullptr && previous != window) SetForegroundWindow(previous);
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
