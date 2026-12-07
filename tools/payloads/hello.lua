-- EXBER proof payload.
-- Leaves a marker the probe can find from outside (Workspace.EXBER_PROOF), so
-- execution is verifiable without reading the in-game console.

local function mark()
    local part = Instance.new("Part")
    part.Name = "EXBER_PROOF"
    part.Anchored = true
    part.CanCollide = false
    part.CanQuery = false
    part.Material = Enum.Material.Neon
    part.Color = Color3.fromRGB(0, 255, 128)
    part.Size = Vector3.new(4, 4, 4)
    part.Position = Vector3.new(0, 60, 0)
    part.Parent = game:GetService("Workspace")
    part:SetAttribute("Source", "EXBER external bytecode")
end

local ok, err = pcall(function()
    print("[EXBER] external bytecode executed")
    warn("[EXBER] external bytecode executed")
    print("[EXBER] LocalPlayer:", tostring(game:GetService("Players").LocalPlayer))
    mark()
end)

if not ok then
    warn("[EXBER] payload error: " .. tostring(err))
end

-- The thread that required this module must not finish, otherwise the client
-- treats the module as done and drops the script we just injected.
while task.wait(9e9) do
    task.wait(9e9)
end
