-- Run in the project root with a Lua interpreter. Exercise the real Game:Tick publisher.
local lastMessage, publications = nil, 0
PortMenu = {Send = function(self, message)
	if string.sub(message, 1, 7) == "player/" then
		lastMessage, publications = tonumber(string.sub(message, 8)), publications + 1
	end
end}
Game = {Tick = function() end, LevelStarted = true, Difficulty = 1, GMode = 0}
GModes = {SingleGame = 0}
dofile("android/port/Gameplay.lua")

local function player(slot, last, weapons)
	return {_Entity = 1, slot = slot, _LastWeaponIndex = last, EnabledWeapons = weapons,
		GetCurWeaponSlotIndex = function(self) return self.slot end,
		GetCurWeapon = function() return {_zoom = 1} end}
end

local function check(owned, current, last, stock, flags)
	Game:Tick(0)
	assert(lastMessage == owned + current * 256 + last * 65536 + stock * 1048576 + flags)
end

local living = 16384 + 8192
Player = player(7, 1, {"PainKiller", "ModShotgun", [7] = "BoltGunHeater"})
check(67, 7, 1, 65, living + 2048 + 4096)
local count = publications
check(67, 7, 1, 65, living + 2048 + 4096)
assert(publications == count)

Player.slot, Player._LastWeaponIndex = 2, 7
check(67, 2, 7, 65, living)
Player.EnabledWeapons[7] = nil
check(3, 2, 0, 1, living)
Player._LastWeaponIndex = Player.slot
check(3, 2, 0, 1, living)
Player._LastWeaponIndex = 1
check(3, 2, 1, 1, living)

Player = player(2, nil, {"PainKiller", "ModShotgun"})
check(3, 2, 0, 1, living)
Player.slot, Player._LastWeaponIndex = 10, 2
check(3, 0, 2, 1, living)
Player.slot, Player._LastWeaponIndex = 2, 10
check(3, 2, 0, 1, living)
Player._died = true
check(0, 0, 0, 0, 0)
print("PASS weapon ownership, stock names, current, last, zoom, respawn, death and demon form")
