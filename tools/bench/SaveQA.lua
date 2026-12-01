-- Device regression helper, never packaged. Back up userdata first. Start in a
-- loaded single-player level; Begin refuses an occupied slot. After Begin,
-- call Damage(), SaveGame:Load(slot), Verify(slot). Restart the app and repeat
-- Load/Verify to check disk persistence. Delete only the newly created QA slot.
PKSaveQA = {}

function PKSaveQA:Begin(slot)
	assert(type(slot) == "number" and slot >= 1 and slot <= 999 and math.floor(slot) == slot)
	assert(Game.GMode == GModes.SingleGame and Game.LevelStarted and Player and Player._Entity)
	local path = string.format("../SaveGames/%03d/", slot)
	local existing = io.open(path.."SaveGame.Info", "r")
	if existing then io.close(existing); error("QA slot is occupied") end
	GOD = true
	Player.Health, Player.Armor, Player.Ammo.Shotgun = 73, 31, 17
	local x, y, z = ENTITY.GetPosition(Player._Entity)
	SaveGame:Save(slot, "Normal")
	local saved = assert(io.open(path.."SaveGame.Info", "r"), "save was not created")
	io.close(saved)
	local f = assert(io.open(path.."PortQA.Info", "w"))
	f:write(string.format("PKSaveExpected={level=%q,x=%.9g,y=%.9g,z=%.9g}\n", Lev._Name, x, y, z))
	f:close()
	io.open("__port__/saveqa_created/"..slot, "r")
end

function PKSaveQA:Damage()
	Player.Health, Player.Armor, Player.Ammo.Shotgun = 11, 0, 1
	local x, y, z = ENTITY.GetPosition(Player._Entity)
	ENTITY.SetPosition(Player._Entity, x + 2, y, z)
end

function PKSaveQA:Verify(slot)
	PKSaveExpected = nil
	DoFile(string.format("../SaveGames/%03d/PortQA.Info", slot), false)
	local expected = assert(PKSaveExpected, "QA baseline is missing")
	assert(Lev._Name == expected.level, "wrong level after load")
	assert(Player.Health == 73 and Player.Armor == 31, "health/armor were not restored")
	assert(Player.Ammo.Shotgun == 17, "ammo was not restored")
	local x, y, z = ENTITY.GetPosition(Player._Entity)
	assert((x-expected.x)^2 + (y-expected.y)^2 + (z-expected.z)^2 < 0.01, "position was not restored")
	io.open("__port__/saveqa_pass/"..slot, "r")
end
