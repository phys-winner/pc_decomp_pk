-- Run with the game's Lua 5.0 interpreter from the project root.
PortMenu = { Send = function() end }
local screen, switches, loads = "board", 0, 0
PMENU = {
	Active = function() return screen == "menu" end,
	SwitchToMenu = function() switches = switches + 1; screen = "menu" end,
}
local expectedSlot, expectedOnly, expectedDemo
SaveGame = { Load = function(self, slot, loadOnly, demo)
	assert(self == SaveGame)
	assert(screen == "menu", "board/map must be closed before loading the world")
	assert(slot == expectedSlot and loadOnly == expectedOnly and demo == expectedDemo)
	loads = loads + 1
	if slot == "error" then error("load failed") end
	screen = "world"
	return "loaded", slot
end }
dofile("android/port/Gameplay.lua")
local wrapper = SaveGame.Load
for i, start in {"board", "map", "world", "menu"} do
	screen = start
	expectedSlot, expectedOnly, expectedDemo = i, i == 2, i == 3
	local before = switches
	local result, slot = SaveGame:Load(expectedSlot, expectedOnly, expectedDemo)
	assert(result == "loaded" and slot == i and screen == "world")
	assert(switches == before + (start == "menu" and 0 or 1))
end
-- Reloading the installation script must not wrap Load again.
dofile("android/port/Gameplay.lua")
assert(SaveGame.Load == wrapper and loads == 4)
screen = "board"
expectedSlot, expectedOnly, expectedDemo = "error", nil, nil
local ok, err = pcall(SaveGame.Load, SaveGame, "error")
assert(not ok and string.find(err, "load failed", 1, true))
assert(screen == "menu", "a failed load leaves a stable menu")
print("PASS load closes board/map, preserves arguments/results/errors, installs once")
