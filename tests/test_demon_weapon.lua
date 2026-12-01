-- Fix Compilation's missing-weapon fallback during demon mode, Lua 5.0.
arg = {}
local lastMessage
PortMenu = { Send = function(self, message)
	if string.sub(message, 1, 7) == "player/" then lastMessage = tonumber(string.sub(message, 8)) end
end }
Game = { Tick = function() end, LevelStarted = true, Difficulty = 1, GMode = 0 }
GModes = { SingleGame = 0 }
local calls = {}
function RawCallMethod(method, entity, slot) table.insert(calls, { method, entity, slot }) end
CPlayer = { WeaponChangeConfirmation = function() end }
Player = {
	_Entity = 7, _CurWeaponIndex = 1, EnabledWeapons = { [10] = "DemonGun" },
	GetCurWeaponSlotIndex = function(self) return self._CurWeaponIndex end,
	GetCurWeapon = function() return nil end
}
dofile("android/port/Gameplay.lua")
Game.IsDemon = true
Game:Tick(0)
assert(calls[1][1] == CPlayer.WeaponChangeConfirmation and calls[1][2] == 7 and calls[1][3] == 10)
local n = table.getn(calls)
Game._DemonProc = { TickCount = 19, EffectTime = 20, FadeInTime = 1, FadeOutTime = 0.2 }
Game:Tick(0)
assert(table.getn(calls) == n)
Player._CurWeaponIndex = 10
Game._DemonProc = nil
Game:Tick(0)
assert(table.getn(calls) == n)
Player._CurWeaponIndex = 1
Game.GMode = 1
Game:Tick(0)
assert(table.getn(calls) == n)
-- Slot 10 still publishes as empty: the touch status word has three slot bits.
Player._CurWeaponIndex = 10
Game.GMode = 0
Game:Tick(0)
local encoded = math.floor(lastMessage / 256)
assert(encoded - math.floor(encoded / 8) * 8 == 0)
print("PASS demon gun recovery, fade-out, multiplayer and touch status")
