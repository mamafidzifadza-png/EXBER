-- Minimal proof of external bytecode execution.
-- Injected into VRNavigation: runs once, prints to the developer console (F9).

script.Parent = nil

coroutine.wrap(function()
    print("[EXBER] external bytecode executed")
    warn("[EXBER] external bytecode executed")

    local ok, players = pcall(function()
        return game:GetService("Players")
    end)
    if ok then
        print("[EXBER] Players service:", tostring(players))
        print("[EXBER] LocalPlayer:", tostring(players.LocalPlayer))
    else
        warn("[EXBER] Players service lookup failed:", tostring(players))
    end
end)()

-- Keep the require that triggered us from returning: Roblox would otherwise
-- treat the module as loaded and hand the caller an empty table.
while task.wait(9e9) do
    task.wait(9e9)
end
