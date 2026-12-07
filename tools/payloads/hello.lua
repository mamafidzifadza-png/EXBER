-- Minimal proof of external bytecode execution.
-- Injected into VRNavigation: runs once, reports to the console (F9) and tries
-- to raise a Roblox notification so the result is visible without the console.

script.Parent = nil

coroutine.wrap(function()
    local marker = "[EXBER] external bytecode executed"
    print(marker)
    warn(marker)

    local okPlayer, players = pcall(function()
        return game:GetService("Players")
    end)
    if okPlayer then
        print("[EXBER] LocalPlayer:", tostring(players.LocalPlayer))
    else
        warn("[EXBER] Players lookup failed:", tostring(players))
    end

    local okNotify = pcall(function()
        game:GetService("StarterGui"):SetCore("SendNotification", {
            Title = "EXBER",
            Text = "External bytecode executed",
            Duration = 8,
        })
    end)
    if not okNotify then
        print("[EXBER] notification unavailable (console only)")
    end
end)()

-- Keep the require that triggered us from returning: Roblox would otherwise
-- treat the module as loaded and hand the caller an empty table.
while task.wait(9e9) do
    task.wait(9e9)
end
