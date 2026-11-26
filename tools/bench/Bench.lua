--============================================================================
-- Painkiller Android port: QA benchmark helpers (development only, not in the APK).
-- tools/pk_bench.py pushes this file into the save folder's overlay as
-- Data/LScripts/Port/Bench.lua and runs it with
--   DoFile('../Data/LScripts/Port/Bench.lua', false)
-- through debug.pk.lua. Lua 5.0 (the game's interpreter).
--============================================================================
PKB = PKB or {}

PKB.Presets = {
	-- the game's "Fastest" preset (PainMenu.GfxQualityPresets[1]) with every extra off and the
	-- smallest world resolution of the port's list
	min = {
		GraphicsQuality = 1,
		TextureQuality = 3, TextureQualityWeapons = 3, TextureQualityArchitecture = 3,
		TextureQualityCharacters = 3, TextureQualitySkies = 3,
		Shadows = 0, WeatherEffects = false, RenderSky = 0, ViewWeaponModel = false,
		WeaponSpecular = false, WeaponNormalMap = false, TextureFiltering = "Bilinear",
		Multisample = "x0", DynamicLights = 0, ParticlesDetail = 1, DecalsStayTime = 1000,
		Coronas = false, DetailTextures = false, Decals = false, Projectors = false,
		Bloom = false, WaterFX = 0, WarpEffects = false,
		PortRenderScale = 25, PortFsrWorld = false, PortFsrUi = false,
	},
	-- "Insane" with every extra on, anisotropic filtering, 4x MSAA (x6 gives one sample on
	-- the port) and the full world resolution
	max = {
		GraphicsQuality = 6,
		TextureQuality = 0, TextureQualityWeapons = 0, TextureQualityArchitecture = 0,
		TextureQualityCharacters = 0, TextureQualitySkies = 0,
		Shadows = 1, WeatherEffects = true, RenderSky = 2, ViewWeaponModel = true,
		WeaponSpecular = true, WeaponNormalMap = true, TextureFiltering = "Anisotropic",
		Multisample = "x4", DynamicLights = 2, ParticlesDetail = 2, DecalsStayTime = 0.2,
		Coronas = true, DetailTextures = true, Decals = true, Projectors = true,
		Bloom = true, WaterFX = 1, WarpEffects = true,
		PortRenderScale = 100, PortFsrWorld = false, PortFsrUi = false,
	},
}

function PKB.Send(name)
	local f = io.open("__port__/" .. name, "r")
	if f then io.close(f) end
end

-- Settings: Cfg and the port's values; most apply at the next start.
function PKB.Preset(name, cap)
	local p = PKB.Presets[name]
	if not p then return end
	for k, v in pairs(p) do Cfg[k] = v end
	if cap then Cfg.PortFpsCap = cap end
	Cfg:Save()
	if PortMenu and PortMenu.Apply then PortMenu:Apply() end
	PKB.Send("bench_preset/" .. name)
end

function PKB.Cap(cap)
	Cfg.PortFpsCap = cap
	if PortMenu and PortMenu.Apply then PortMenu:Apply() end
end

-- A level as a new game reaches it (PainMenu:LoadLevel: the menu closes, Lev._Name and the
-- engine's reload message, as the level map's "Play" does), on Insomnia so the cheats work.
-- From the main menu or from a level (the menu is opened first, as Escape does).
function PKB.Load(name)
	PKB.combat = nil
	PKB.Send("qa_hold/0")
	Game.GameInProgress = true
	Game.LevelStarted = false
	Game.Difficulty = 1
	Game.AddOn = string.sub(name, 1, 2) == "C6"
	if Game.AddOn then Levels = LevelsAddOn else Levels = LevelsMain end
	PainMenu:LoadLevel(name)
end

-- After the load: the player cannot die while the window runs.
function PKB.Ready()
	GOD = true
	PKB.Send("bench_ready")
end

function PKB.Bench(seconds, label)
	PKB.Send("bench/" .. seconds .. "/" .. label)
end

-------------------------------------------------------------------- combat
-- A horde of the level's own common monsters (the templates its spawn points and placed
-- monsters use most, so their models are loaded) on a grid in front of the player, topped
-- up while it lasts; the player holds fire with the rocket launcher, ammo refilled.
function PKB.Templates(limit)
	local count = {}
	for i, o in GObjects.Elements do
		local t = o.SpawnTemplate
		if type(t) ~= "string" or t == "" then
			if o.AiParams and type(o.BaseObj) == "string" then t = o.BaseObj else t = nil end
		end
		-- ordinary monsters only: a boss (Thor 4000, the Necrogiant ...) is not a horde
		if t and Templates[t] and Templates[t].AiParams and (Templates[t].Health or 0) > 0 and Templates[t].Health <= 300 then
			count[t] = (count[t] or 0) + (o.SpawnTemplate and (o.MaxMonstersInAction or 1) or 1)
		end
	end
	local list = {}
	for t, n in pairs(count) do table.insert(list, { t, n }) end
	table.sort(list, function(a, b) return a[2] > b[2] end)
	local out = {}
	for i = 1, math.min(limit or 3, table.getn(list)) do out[i] = list[i][1] end
	-- a boss arena has none of its own: the zombie soldier of chapter 1 (its model loads at the first spawn)
	if table.getn(out) == 0 and Templates["Zombie_Soldier.CActor"] then out[1] = "Zombie_Soldier.CActor" end
	return out
end

function PKB.SpawnOne(k)
	local c = PKB.combat
	local n = table.getn(c.templates)
	if n == 0 then return end
	local slot = math.mod(k - 1, c.count)
	local t = c.templates[math.mod(k - 1, n) + 1]
	local d = c.near + math.floor(slot / c.cols) * c.step
	local side = (math.mod(slot, c.cols) - (c.cols - 1) / 2) * c.spread
	local x = c.px + c.fx * d + c.rx * side
	local z = c.pz + c.fz * d + c.rz * side
	local obj = GObjects:Add(TempObjName(), CloneTemplate(t))
	obj.Pos:Set(x, c.py + 0.5, z)
	obj.angle = math.atan2(c.px - x, c.pz - z)
	obj.angleDest = obj.angle
	obj:Apply()
	if obj.Synchronize then obj:Synchronize() end
	table.insert(c.spawned, obj)
	c.total = c.total + 1
end

function PKB.Alive()
	local c = PKB.combat
	local alive, kept = 0, {}
	for i = 1, table.getn(c.spawned) do
		local o = c.spawned[i]
		if o and not o._died and not o._ToKill then
			alive = alive + 1
			table.insert(kept, o)
		end
	end
	c.spawned = kept
	return alive
end

-- God mode does not cover a death zone (CPlayer:InDeathZone -> OnDamage(999, OutOfLevel)): during
-- combat a zone only reports itself and puts the player back on the spot; any other death reports
-- its attack type. Per-object fields: the player's methods may be copied from CPlayer by Clone.
function PKB.GuardPlayer()
	local p = Player
	if not p or p._pkbGuard then return end
	p._pkbGuard = true
	local zone, damage = p.InDeathZone, p.OnDamage
	p.InDeathZone = function(self, x, y, z, name)
		local c = PKB.combat
		if not c then return zone(self, x, y, z, name) end
		c.zones = (c.zones or 0) + 1
		if c.zones <= 3 then
			local pos = string.gsub(tostring(x) .. "_" .. tostring(y) .. "_" .. tostring(z), "[^%w_%-]", "p")
			PKB.Send(string.format("bench_deathzone/%s/%s/t%.1f/alive%d", string.gsub(tostring(name), "[^%w_]", "_"),
				pos, (INP.GetTime and INP.GetTime() or 0) - (c.t0 or 0), PKB.Alive()))
		end
		if self._Entity then
			ENTITY.SetPosition(self._Entity, c.px, c.py, c.pz)
			ENTITY.SetVelocity(self._Entity, 0, 0, 0)
		end
	end
	p.OnDamage = function(self, amount, killer, attack_type, ...)
		local was = self._died
		damage(self, amount, killer, attack_type, unpack(arg))
		if PKB.combat and self._died and not was then
			PKB.Send(string.format("bench_kill/%s/%d", tostring(attack_type), math.floor(amount or 0)))
		end
	end
end

function PKB.Combat(count, weapon, fire)
	if not Player or not Player._Entity then return end
	local fx, fy, fz = CAM.GetForwardVector()
	local l = math.sqrt(fx * fx + fz * fz)
	if l < 0.01 then fx, fz, l = 0, 1, 1 end
	fx, fz = fx / l, fz / l
	PKB.combat = {
		count = count or 24, templates = PKB.Templates(3), spawned = {}, serial = 0, total = 0,
		px = Player.Pos.X, py = Player.Pos.Y, pz = Player.Pos.Z,
		fx = fx, fz = fz, rx = fz, rz = -fx, near = 8, step = 2.5, spread = 2.0, cols = 6,
		next_top = 0, next_ammo = 0, t0 = INP.GetTime and INP.GetTime() or 0,
	}
	GOD = true
	PKB.GuardPlayer()
	Console:Cmd_PKWEAPONS()
	if weapon then Player:TryToChangeWeapon(weapon) end
	for k = 1, PKB.combat.count do
		PKB.combat.serial = PKB.combat.serial + 1
		PKB.SpawnOne(PKB.combat.serial)
	end
	PKB.Send("qa_hold/" .. (fire or 1))
	local names = ""
	for i = 1, table.getn(PKB.combat.templates) do names = names .. "/" .. string.gsub(PKB.combat.templates[i], "[^%w_]", "_") end
	PKB.Send("bench_combat/" .. PKB.combat.count .. names)
end

-- The game-over camera: the player dies where it stands (as a death zone kills).
function PKB.Die()
	if Player and not Player._died then Player:OnDamage(999, nil, AttackTypes.OutOfLevel) end
end

function PKB.StopCombat()
	PKB.Send("qa_hold/0")
	if PKB.combat then PKB.Send("bench_combat_end/" .. PKB.combat.total .. "/" .. PKB.Alive() .. "/" .. (PKB.combat.snaps or 0) .. "/" .. (PKB.combat.nans or 0)) end
	PKB.combat = nil
end

if not PKB.GameTick then
	PKB.GameTick = Game.Tick
	function Game:Tick(delta)
		PKB.GameTick(self, delta)
		local c = PKB.combat
		if not c then return end
		local now = INP.GetTime and INP.GetTime() or 0
		if now >= c.next_ammo and Player then
			c.next_ammo = now + 1
			Player.Ammo = Clone(CPlayer.s_SubClass.Ammo)
			-- god mode does not cover a death zone (AttackTypes.OutOfLevel): rocket blasts can throw
			-- the player into one; keep the health up and report a death (the window is then void)
			if not Player._died and (Player.Health or 0) < 100 then Player.Health = 100 end
		end
		-- Rocket blasts push the player, and a push into a death zone kills through god mode (the
		-- level reloads inside the window: 0.2-2 fps, then an empty level). Keep the player on the
		-- spot the combat started from; a death is still reported.
		if Player and Player._Entity and not Player._died then
			local x, y, z = ENTITY.GetPosition(Player._Entity)
			local dx, dy, dz = x - c.px, y - c.py, z - c.pz
			local d2 = dx * dx + dy * dy + dz * dz
			-- not (d2 <= r2): a NaN position (seen with rocket fire in Enclave) snaps too
			if not (d2 <= 1.5 * 1.5) then
				ENTITY.SetPosition(Player._Entity, c.px, c.py, c.pz)
				ENTITY.SetVelocity(Player._Entity, 0, 0, 0)
				c.snaps = (c.snaps or 0) + 1
				if d2 ~= d2 then c.nans = (c.nans or 0) + 1 end
			end
		end
		if Player and Player._died and not c.died then
			c.died = true
			PKB.Send("bench_died")
		end
		if now >= c.next_top then
			c.next_top = now + 0.5
			local alive = PKB.Alive()
			for k = alive + 1, c.count do
				c.serial = c.serial + 1
				PKB.SpawnOne(c.serial)
			end
		end
	end
end

-- The level is up: the engine calls Game:OnPlay(true) once its load has finished.
if not PKB.OnPlay then
	PKB.OnPlay = Game.OnPlay
	function Game:OnPlay(firstTime)
		PKB.OnPlay(self, firstTime)
		if firstTime and Lev and Lev._Name then PKB.Send("bench_play/" .. Lev._Name) end
	end
end

PKB.Send("bench_lua")
