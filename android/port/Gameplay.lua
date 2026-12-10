-- Runs after Port.lua has installed the menu, while Game and the player templates exist.
if PortMenu and PortOptions then
	local function applyFov()
		local fov = Cfg.PortPlayerFov
		if PortMenu.appliedPlayerFov == 0 or not Cfg.PortBaseFov then Cfg.PortBaseFov = Cfg.FOV end
		local previous = Cfg.FOV
		Cfg.FOV = fov > 0 and fov or Cfg.PortBaseFov
		if PainMenu.cameraFOV == previous then PainMenu.cameraFOV = Cfg.FOV end
		PortMenu.appliedPlayerFov = fov
		PortMenu:Send("view_weapon/" .. Cfg.PortWeaponFov)
	end
	applyFov()
	local apply = PortMenu.Apply
	function PortMenu:Apply()
		applyFov()
		apply(self)
	end

	if CWeapon and CWeapon.ClientTick2 then
		local weaponTick = CWeapon.ClientTick2
		function CWeapon:ClientTick2(delta)
			local effectiveFov = Cfg.FOV
			-- The stock view model placement nudges the weapon along Z using Cfg.FOV.
			Cfg.FOV = 95
			weaponTick(self, delta)
			Cfg.FOV = effectiveFov
		end
	end

	local w = PortValues.displayWidth or 1024
	local h = PortValues.displayHeight or 768
	if w > 0 and h > 0 then
		local a, b = w, h
		while b > 0 do a, b = b, math.mod(a, b) end
		local scales = {25, 33, 40, 50, 60, 67, 75, 85, 90, 100}
		local selected = Cfg.PortRenderScale
		table.insert(scales, selected)
		table.sort(scales)
		local choices, labels, seen = {}, {}, {}
		for i = 1, table.getn(scales) do
			local pct = scales[i]
			local n = math.max(1, math.floor((a * pct + 50) / 100))
			if not seen[n] or pct == selected or (pct == 100 and choices[seen[n]] ~= selected) then
				local index = seen[n] or (table.getn(choices) + 1)
				seen[n] = index
				choices[index] = pct
				labels[index] = string.format("%dx%d (%d%%)", w / a * n, h / a * n, math.floor(n * 100 / a + 0.5))
			end
		end
		local resolution = PortOptions.items.RenderScale
		resolution.type = MenuItemTypes.TextButtonEx
		resolution.values, resolution.visible = choices, labels
		local items = VideoOptions and VideoOptions.items.GeneralTab and VideoOptions.items.GeneralTab.items
		if items and items.Resolution then
			local row = items.Resolution
			row.option = resolution.option
			row.desc, row.values, row.visible = resolution.desc, choices, labels
			row.applyRequired = false
			items.Resolution = nil -- The stock item name asks R3D for the desktop mode list.
			items.RenderResolution = row
			VideoOptions.backAction = string.gsub(VideoOptions.backAction, "^PainMenu:ApplySettings%(false%)%;", "PainMenu:ApplySettings(false); PortMenu:Apply();")
			VideoOptions.applyAction = string.gsub(VideoOptions.applyAction, "^PainMenu:ApplySettings%(true%)%;", "PainMenu:ApplySettings(true); PortMenu:Apply();")
		end
	end
end

-- SaveGame.Load only deactivates PainMenu; an open board/map would keep drawing
-- over the restored world. SwitchToMenu closes those screens through the engine.
if SaveGame and SaveGame.Load and not PortMenu.SaveGameLoad then
	PortMenu.SaveGameLoad = SaveGame.Load
	function SaveGame:Load(slot, loadOnly, demo)
		if not PMENU.Active() then PMENU.SwitchToMenu() end
		return PortMenu.SaveGameLoad(self, slot, loadOnly, demo)
	end
end

-- Fix Compilation's nil-weapon fallback keeps the first enabled weapon. While
-- the demon gun is enabled that is slot 1, so the hidden painkiller fires
-- instead of DemonGun. WeaponChangeConfirmation is what EnableDemon uses;
-- TryToChangeWeapon returns immediately during the morph and cannot put it back.
-- The last second restores the previous weapon while Game.IsDemon is still set.
local function keepDemonGun()
	if not Game or not GModes or Game.GMode ~= GModes.SingleGame or not Game.IsDemon or not Player or not Player._Entity then return end
	if not Player.EnabledWeapons or Player.EnabledWeapons[10] ~= "DemonGun" then return end
	if Player._CurWeaponIndex == 10 then return end
	local proc = Game._DemonProc
	if proc and type(proc.TickCount) == "number" and type(proc.EffectTime) == "number" and
		type(proc.FadeInTime) == "number" and type(proc.FadeOutTime) == "number" and
		proc.TickCount > proc.EffectTime - proc.FadeOutTime - proc.FadeInTime then
		return
	end
	if CPlayer and CPlayer.WeaponChangeConfirmation and type(RawCallMethod) == "function" then
		RawCallMethod(CPlayer.WeaponChangeConfirmation, Player._Entity, 10)
	end
end

-- A synchronous load can finish between screen-state polls. NewLevel is also
-- used by save restoration, so invalidate the touch epoch before either path.
if PortMenu and Game and Game.NewLevel and not PortMenu.AutoJumpNewLevel then
	PortMenu.AutoJumpNewLevel = Game.NewLevel
	function Game:NewLevel(name, map, wpm, scale)
		PortMenu:Send("autojump_reset")
		return PortMenu.AutoJumpNewLevel(self, name, map, wpm, scale)
	end
end

if PortMenu and Game and not PortMenu.GameTick then
	PortMenu.GameTick = Game.Tick
	-- Keep the slot selectable if a mod substitutes a weapon with another name.
	local stockWeapons = {"PainKiller", "Shotgun", "StakeGunGL", "MiniGunRL", "DriverElectro", "RifleFlameThrower", "BoltGunHeater"}
	function Game:Tick(delta)
		PortMenu.GameTick(self, delta)
		keepDemonGun()
		-- Optional QA observation of actual physics jumps, separate from input edges.
		if PortValues and PortValues.autoJumpDebug == 1 and Player and Player._Entity then
			local jumped = ENTITY.PO_JumpedInLastAction(Player._Entity)
			if jumped and not PortMenu.qaJumped then PortMenu:Send("qa_jump") end
			PortMenu.qaJumped = jumped
		end
		local status = 0
		if self.LevelStarted and Player and Player._Entity and not Player._died then
			status = 16384
			local slot = Player:GetCurWeaponSlotIndex() or 0
			if slot < 1 or slot > 7 then slot = 0 end
			local weapons = Player.EnabledWeapons or {}
			for i = 1, 7 do
				if weapons[i] then
					local bit = 2 ^ (i - 1)
					status = status + bit
					if weapons[i] == stockWeapons[i] then status = status + bit * 1048576 end
				end
			end
			-- CPlayer:WeaponChangeConfirmation saves the outgoing slot on the player itself.
			local lastEquipped = Player._LastWeaponIndex or 0
			if lastEquipped < 1 or lastEquipped > 7 or lastEquipped == slot or not weapons[lastEquipped] then
				lastEquipped = 0
			end
			local weapon = Player:GetCurWeapon()
			status = status + slot * 256 + lastEquipped * 65536
			-- Only the Boltgun reads UIActions.Zoom in the stock and patched weapons.
			if slot == 7 and weapon then
				status = status + 2048
				if weapon._zoom and weapon._zoom > 0 then status = status + 4096 end
			end
			if self.GMode == GModes.SingleGame and self.Difficulty <= 1 then status = status + 8192 end
		end
		if PortMenu.playerStatus ~= status then
			PortMenu.playerStatus = status
			PortMenu:Send("player/" .. string.format("%d", status))
		end
	end
end

-- Lua 5.0's collector stops the world: mark everything alive, then free every dead object
-- through the game's own malloc. The stock Game_GC (PCFSystem::TickEngine calls it every
-- frame) sets the threshold back to 30 MB, so garbage piles up to 30 MB and one collection
-- costs 30-50 ms on a phone: the worst frame of a minute. In single player the port collects
-- once the heap has grown 6 MB over what the last collection kept, never later than the
-- stock 30 MB: the same work in pauses of about a third (more, shorter collections).
if Game_GC and not PortMenu.GameGC then
	PortMenu.GameGC = Game_GC
	PortMenu.gcBase = nil
	function Game_GC()
		if not Game or Game.GMode ~= GModes.SingleGame then return PortMenu.GameGC() end
		local used = gcinfo()
		if not PortMenu.gcBase or used < PortMenu.gcLast then PortMenu.gcBase = used end
		PortMenu.gcLast = used
		local limit = PortMenu.gcBase + 6000
		if limit > 30000 then limit = 30000 end
		collectgarbage(limit)
		local after = gcinfo()
		if after < used then PortMenu.gcBase = after end
		PortMenu.gcLast = after
	end
end

PortMenu.installed = true
PortMenu:Send("installed")
