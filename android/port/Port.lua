--============================================================================
-- Painkiller Android port: the port's options inside the game's own menus.
--
-- android/host/pk_port.c writes this file to the save folder's overlay as
-- Data/LScripts/Port/Port.lua, with PortValues (the port's current settings)
-- in front, and runs it with DoFile once the menus are defined. It adds:
--   * Options > Android: picture, frame rate and touch controls, built from
--     the game's own sliders, checkboxes and switches;
--   * Video > Advanced: the switch of the blur that a hit leaves on the
--     screen (TPlayerHit.CProcess), on by default;
--   * a HUD in the screen's proportions instead of a stretched 4:3 one;
--   * the multiplayer player model at the size of its frame;
--   * one-time new defaults: Bloom and mouse smoothing off, no RSX 3D sound.
-- Settings go back to the port as names of files it never creates:
-- io.open("__port__/set/<key>=<value>") and io.open("__port__/<command>").
-- Lua 5.0 (the game's interpreter).
--============================================================================
if PortMenu and PortMenu.installed then return end
if not (OptionsMenu and OptionsMenu.items and VideoOptions and VideoOptions.items and PainMenu and MenuItemTypes) then
	return
end

PortMenu = PortMenu or {}

-- Translation arguments follow this order.
local language = type(Cfg) == "table" and Cfg.Language or nil
local columns = { english = 1, russian = 2, german = 3, french = 4,
	italian = 5, spanish = 6, czech = 7, polish = 8 }
local column = columns[language] or 1
local glyphs = PortTextGlyphs and PortTextGlyphs[language]
local function L(english, ...)
	local text = arg[column - 1]
	if not text or text == "" then text = english end
	if glyphs then
		-- Lua 5.0 has no Unicode library. Each lookup converts one UTF-8
		-- character into the byte understood by the current game font.
		text = string.gsub(text, "[\194-\244][\128-\191]+", function(char) return glyphs[char] or "?" end)
	end
	return text
end

--------------------------------------------------------------- the port's link
function PortMenu:Send(name)
	local f = io.open("__port__/" .. name, "r")
	if f then io.close(f) end
end

local values = PortValues or {}
local function value(key, default)
	local v = values[key]
	if v == nil then return default end
	return v
end
local function flag(key, default)
	return value(key, default and 1 or 0) ~= 0
end

Cfg.PortRenderScale = value("renderScale", 100)
Cfg.PortUIPercent = value("uiPercent", 100)
Cfg.PortAspect = value("aspect", 0)
Cfg.PortFsrWorld = flag("fsrWorld", false)
Cfg.PortFsrUi = flag("fsrUi", false)
Cfg.PortFpsCap = value("fpsCap", 60)
Cfg.PortTouchVisible = flag("touchVisible", true)
Cfg.PortTouchLeft = flag("touchLeft", false)
Cfg.PortTouchLook = value("touchLookPct", 100)
Cfg.PortTouchOpacity = value("touchOpacityPct", 65)
Cfg.PortTouchScale = value("touchScalePct", 100)
Cfg.PortTouchInvertY = flag("touchInvertY", false)
Cfg.PortTouchStaticStick = flag("touchStaticStick", false)
Cfg.PortTouchAcceleration = flag("touchAcceleration", true)
Cfg.PortWeaponTap = value("weaponTap", 1)
Cfg.PortWeaponWheel = flag("weaponWheel", true)
Cfg.PortWeaponSwipe = flag("weaponSwipe", true)
Cfg.PortWeaponButtons = flag("weaponButtons", true)
Cfg.PortHudScale = value("hudScale", 100)
Cfg.PortPlayerFov = value("playerFov", 0)
Cfg.PortWeaponFov = value("weaponFov", 0)
Cfg.PortAutoJump = value("autoJump", 0)
Cfg.PortGyroMode = value("gyroMode", 0)
Cfg.PortGyroPct = value("gyroPct", 100)
Cfg.PortCheats = flag("cheats", false)

-- Keep stock fix-compilation compatibility behavior without its version-specific menu entry.
PortMenu.fixes = { found = flag("fixesFound", false), fixes = flag("fixes", false), gameplay = flag("fixesGameplay", false) }
if PortMenu.fixes.gameplay and Game and type(Game.ResetSilverCardsVars) == "function" and not PortMenu.ResetSilverCards then
	PortMenu.ResetSilverCards = Game.ResetSilverCardsVars
	Game.ResetSilverCardsVars = function(self, a, b, c)
		PortMenu.ResetSilverCards(self, a, b, c)
		self.Demon_Counter = self.Demon_HowManyCorpses
	end
end
PortMenu.baseHudSize = Cfg.PortHudSizeBase or PortMenu.baseHudSize or Cfg.HUDSize
Cfg.PortHudSizeBase = PortMenu.baseHudSize
Cfg.HUDSize = PortMenu.baseHudSize * Cfg.PortHudScale / 100 * Cfg.PortUIPercent / 100

local keys = {
	{ "renderScale", "PortRenderScale" }, { "uiPercent", "PortUIPercent" },
	{ "aspect", "PortAspect" },
	{ "fsrWorld", "PortFsrWorld" }, { "fsrUi", "PortFsrUi" },
	{ "fpsCap", "PortFpsCap" },
	{ "touchVisible", "PortTouchVisible" }, { "touchLeft", "PortTouchLeft" },
	{ "touchLookPct", "PortTouchLook" }, { "touchOpacityPct", "PortTouchOpacity" },
	{ "touchScalePct", "PortTouchScale" }, { "touchInvertY", "PortTouchInvertY" },
	{ "touchStaticStick", "PortTouchStaticStick" }, { "touchAcceleration", "PortTouchAcceleration" },
	{ "weaponTap", "PortWeaponTap" }, { "weaponWheel", "PortWeaponWheel" },
	{ "weaponSwipe", "PortWeaponSwipe" }, { "weaponButtons", "PortWeaponButtons" },
	{ "hudScale", "PortHudScale" }, { "playerFov", "PortPlayerFov" }, { "weaponFov", "PortWeaponFov" },
	{ "autoJump", "PortAutoJump" }, { "gyroMode", "PortGyroMode" }, { "gyroPct", "PortGyroPct" }, { "cheats", "PortCheats" },
}

function PortMenu:Apply()
	for i = 1, table.getn(keys) do
		local v = Cfg[keys[i][2]]
		if v == true then v = 1 elseif v == false or v == nil then v = 0 end
		self:Send("set/" .. keys[i][1] .. "=" .. string.format("%d", v))
	end
	Cfg.HUDSize = self.baseHudSize * Cfg.PortHudScale / 100 * Cfg.PortUIPercent / 100
	self:Send("apply")
end

----------------------------------------------------------- one-time defaults
-- The port's defaults for a slow mobile GPU and a touch screen; once, so a
-- player who turns them back on keeps them.
if Cfg.PortDefaults == nil then
	Cfg.Bloom = false
	Cfg.SmoothMouse = false
	if MOUSE and MOUSE.SetSmooth then MOUSE.SetSmooth(false) end
	if PainMenu.SetBloom then PainMenu:SetBloom() end
	-- RAD's RSX 3D provider drops the frame rate; the software provider is the safe one.
	if Cfg.SoundProvider3D and string.find(string.lower(Cfg.SoundProvider3D), "rsx", 1, true) then
		Cfg.SoundProvider3D = "Miles Fast 2D Positional Audio"
		SOUND.ApplySoundSettings(Cfg.MasterVolume, 100, Cfg.SfxVolume, Cfg.SpeakersSetup,
			Cfg.SoundPan, Cfg.ReverseStereo, Cfg.SoundProvider3D)
	end
	Cfg.PortDefaults = 1
	Cfg:Save()
end
-- EAX reverb can be unstable and expensive on mobile; set it off once, then
-- leave later player changes untouched.
if Cfg.PortEaxDefaulted == nil then
	Cfg.EAXAcoustics = false
	Cfg.PortEaxDefaulted = true
	if SOUND and SOUND.SetRoomType then SOUND.SetRoomType(0, 0, 0) end
	Cfg:Save()
end

-- Apply the new Bloom default once to existing profiles as well.
if Cfg.PortBloomDefaulted == nil then
	Cfg.Bloom = false
	Cfg.PortBloomDefaulted = true
	if PainMenu.SetBloom then PainMenu:SetBloom() end
	Cfg:Save()
end

function PortMenu:WarnBloom(enabled)
	if not enabled or self.bloomWarningSent then return end
	self.bloomWarningSent = true
	self:Send("set/bloomWarning=1")
	self:Send("apply")
end

-- Catch presets and Apply/Back as well as the checkbox itself.
if type(PainMenu.SetBloom) == "function" and not PortMenu.SetBloom then
	PortMenu.SetBloom = PainMenu.SetBloom
	PainMenu.SetBloom = function(self)
		PortMenu.SetBloom(self)
		PortMenu:WarnBloom(Cfg.Bloom)
	end
end
local bloomTab = VideoOptions.items.AdvancedTab
if bloomTab and bloomTab.items and bloomTab.items.Bloom then
	bloomTab.items.Bloom.action = "PortMenu:WarnBloom(PMENU.IsItemChecked('Bloom'))"
end

------------------------------------------------------------ hit blur switch
-- TPlayerHit.CProcess blends the last frames with WORLD.SetRenderTarget after
-- a close hit (nothing else uses that call). The engine's WORLD library is
-- read-only, so the process's Tick runs in an environment whose WORLD lets
-- the blend through only while the switch is on: the camera shake stays.
if Cfg.PortDamageBlur == nil then Cfg.PortDamageBlur = true end
PortMenu.World = PortMenu.World or setmetatable({
	SetRenderTarget = function(target, a, b, c, d, e, f, g)
		if target ~= 0 and not Cfg.PortDamageBlur then return WORLD.SetRenderTarget(0) end
		return WORLD.SetRenderTarget(target, a, b, c, d, e, f, g)
	end,
}, { __index = function(t, k) return WORLD[k] end })

function PortMenu:WrapHit(o)
	if type(o) ~= "table" or type(o.Tick) ~= "function" or o._portHit then return end
	local env = setmetatable({ WORLD = self.World }, { __index = getfenv(o.Tick) })
	setfenv(o.Tick, env)
	if type(o.Delete) == "function" then setfenv(o.Delete, env) end
	o._portHit = true
end

if type(CloneTemplate) == "function" and not PortMenu.CloneTemplate then
	PortMenu.CloneTemplate = CloneTemplate
	CloneTemplate = function(name, a, b, c, d)
		local o = PortMenu.CloneTemplate(name, a, b, c, d)
		if name == "TPlayerHit.CProcess" then pcall(PortMenu.WrapHit, PortMenu, o)
		elseif name == "EndLevel.CProcess" and type(o) == "table" then PortMenu:FitPanel(o.PostRender) end
		return o
	end
end
if type(TPlayerHit) == "table" then pcall(PortMenu.WrapHit, PortMenu, TPlayerHit) end

local advanced = VideoOptions.items.AdvancedTab
if advanced and advanced.items and not advanced.items.PortDamageBlur then
	advanced.items.PortDamageBlur = {
		type = MenuItemTypes.Checkbox,
		text = L("Hit blur", "Размытие при ударе",
			"Trefferunschärfe", "Flou d’impact", "Sfocatura da impatto", "Desenfoque al recibir daño", "Rozmytí při zásahu", "Rozmycie po trafieniu"),
		desc = L("Blurs the picture when a monster hits you; it costs frame rate",
			"Размывает изображение при ударе монстра; снижает частоту кадров",
			"Verwischt das Bild bei einem Monstertreffer. Kann die Bildrate senken.", "Floute l’image quand un monstre vous touche. Peut réduire les FPS.", "Sfoca l’immagine quando un mostro ti colpisce. Può ridurre gli FPS.", "Difumina la imagen cuando te golpea un monstruo. Puede bajar los FPS.", "Rozmaže obraz při zásahu od nestvůry. Může snížit snímkovou frekvenci.", "Rozmywa obraz po trafieniu przez potwora. Może obniżyć liczbę klatek."),
		option = "PortDamageBlur",
		valueOn = true,
		valueOff = false,
		x = -1,
		y = 542,
		action = "",
		align = MenuAlign.Left,
	}
end

--------------------------------------------------------------- neutral color
-- Version 2 can leave a very bright inherited ramp. Nothing at startup can
-- tell a chosen picture from that ramp, so only these actions change it.
-- The three video sliders are rebuilt from Cfg the next time that screen opens.
local function colorNumber(n)
	return type(n) == "number" and n == n and n > -1000 and n < 1000
end

function PortMenu:HasColorBackup()
	return Cfg.PortColorPrev == 1 and colorNumber(Cfg.PortColorPrevContrast)
		and colorNumber(Cfg.PortColorPrevGamma) and colorNumber(Cfg.PortColorPrevBrightness)
end

function PortMenu:SyncColorSliders()
	local general = VideoOptions and VideoOptions.items and VideoOptions.items.GeneralTab
	local items = general and general.items
	if items then
		if items.Contrast then items.Contrast.currValue = Cfg.Contrast end
		if items.Gamma then items.Gamma.currValue = Cfg.Gamma end
		if items.Brightness then items.Brightness.currValue = Cfg.Brightness end
	end
	-- No PMENU setter exists for a slider. Rebuilding the open video screen is
	-- the only way the knobs follow Cfg before the player leaves it.
	if self.colorRefreshing or not PainMenu or PainMenu.currScreen ~= VideoOptions then return end
	if type(PainMenu.ActivateScreen) ~= "function" then return end
	self.colorRefreshing = true
	PainMenu:ActivateScreen(VideoOptions)
	self.colorRefreshing = false
end

function PortMenu:ShowColorRestore(show)
	local item = PortOptions and PortOptions.items and PortOptions.items.RestoreColor
	if item then item.visible = show and true or false end
	if PMENU and type(PMENU.SetItemVisibility) == "function" then
		PMENU.SetItemVisibility("RestoreColor", show and true or false)
	end
end

function PortMenu:ApplyColor(contrast, gamma, brightness)
	Cfg.Contrast = contrast
	Cfg.Gamma = gamma
	Cfg.Brightness = brightness
	if R3D and type(R3D.SetContrastGammaAndBrightness) == "function" then
		R3D.SetContrastGammaAndBrightness(contrast, gamma, brightness)
	end
	self:SyncColorSliders()
	if type(Cfg.Save) == "function" then Cfg:Save() end
end

function PortMenu:ResetColor()
	local contrast, gamma, brightness = Cfg.Contrast, Cfg.Gamma, Cfg.Brightness
	if colorNumber(contrast) and colorNumber(gamma) and colorNumber(brightness)
		and not (contrast == 0.5 and gamma == 1 and brightness == 0.5) then
		Cfg.PortColorPrevContrast = contrast
		Cfg.PortColorPrevGamma = gamma
		Cfg.PortColorPrevBrightness = brightness
		Cfg.PortColorPrev = 1
	end
	self:ApplyColor(0.5, 1, 0.5)
	self:ShowColorRestore(self:HasColorBackup())
end

function PortMenu:RestoreColor()
	if not self:HasColorBackup() then return end
	local contrast = Cfg.PortColorPrevContrast
	local gamma = Cfg.PortColorPrevGamma
	local brightness = Cfg.PortColorPrevBrightness
	Cfg.PortColorPrevContrast = nil
	Cfg.PortColorPrevGamma = nil
	Cfg.PortColorPrevBrightness = nil
	Cfg.PortColorPrev = nil
	self:ApplyColor(contrast, gamma, brightness)
	self:ShowColorRestore(false)
end

------------------------------------------------------------- widescreen HUD
-- The HUD is laid out on a 1024x768 grid and stretched to the screen, so on a
-- 20:9 phone every icon and digit is 1.7 times too wide. The HUD's drawing
-- functions run in an environment whose HUD draws each quad at the height's
-- scale on both axes and keeps it at its edge: the left group stays at the
-- left edge, the right group at the right one, the rest around the centre.
-- Full-width layers keep the full width; the statistics table, whose stars
-- follow its text, is left as it is. The idea of Peppins' widescreen HUD in
-- Widescreen HUD fitting, done at draw time for HUD scripts.
PortMenu.HudFit = PortMenu.HudFit or {}
local fit = PortMenu.HudFit

local function hud_zone(x, mw)
	if fit.off then return nil end
	local w, h = R3D.ScreenSize()
	if type(w) ~= "number" or type(h) ~= "number" or not (w > 0) or not (h > 0) then return nil end
	local u, s = w / 1024, h / 768
	if s >= u * 0.98 then return nil end
	local vw = mw / u
	if vw <= 0 or vw >= 1024 then return nil end
	if fit.zone then return fit.zone, w, u, s, h end
	local c = x / u + vw / 2
	if c < 256 then return 1, w, u, s, h end
	if c > 768 then return 3, w, u, s, h end
	return 2, w, u, s, h
end

local function zone_x(zone, x, w, u, s)
	if zone == 1 then return x / u * s end
	if zone == 3 then return w - (1024 - x / u) * s end
	return w / 2 + (x / u - 512) * s
end

-- These two untextured calls have raw-pixel heights or widths. Match their
-- actual positions and dimensions so unrelated small icons still get fitted.
function fit.raw_pixels(name, texture, x, y, mw, mh, w, h, u, s)
	if name ~= "DrawQuadRGBA" or texture ~= nil or type(x) ~= "number" or
		type(y) ~= "number" or type(mw) ~= "number" or type(mh) ~= "number" then return false end
	local speedmeter = mh == 13 and math.abs(x - (w / 2 - 50)) < 0.01 and math.abs(y - (h - 17)) < 0.01
	local separator = mh == 1 and math.abs(x - 300 * u) < 0.01 and
		math.abs(y - (h / 2 - 5 * s)) < 0.01 and math.abs(mw - 440 * u) < 0.01
	return speedmeter or separator
end

-- Lua 5.0 varargs keep the caller's argument count (arg.n): the engine tells
-- the variants of a call apart by it.
local function fitted(name, pivot)
	return function(...)
		local x, y, mw, mh = arg[2], arg[3], arg[4], arg[5]
		if type(x) == "number" and type(mw) == "number" then
			local zone, w, u, s, h = hud_zone(x, mw)
			if zone and not fit.raw_pixels(name, arg[1], x, y, mw, mh, w, h, u, s) then
				arg[2] = zone_x(zone, x, w, u, s)
				arg[4] = mw / u * s
				if pivot and type(arg[pivot]) == "number" then arg[pivot] = zone_x(zone, arg[pivot], w, u, s) end
			end
		end
		return HUD[name](unpack(arg))
	end
end

fit.HUD = fit.HUD or setmetatable({
	DrawQuad = fitted("DrawQuad"),
	DrawQuadRGBA = fitted("DrawQuadRGBA"),
	DrawQuadRotated = fitted("DrawQuadRotated", 7),
}, { __index = function(t, k) return HUD[k] end })

local function unfitted(f)
	return function(a, b, c, d, e, g, h, i, j)
		fit.off = true
		local ok, err = pcall(f, a, b, c, d, e, g, h, i, j)
		fit.off = false
		if not ok then error(err) end
	end
end

function PortMenu:FitHud()
	if type(Hud) ~= "table" or type(Hud.Render) ~= "function" then return end
	if fit.env and getfenv(Hud.Render) == fit.env then return end
	local base = getfenv(Hud.Render)
	fit.env = setmetatable({ HUD = fit.HUD }, { __index = base, __newindex = base })
	for _, name in { "DrawSingleStat", "DrawSingleStat2" } do
		if type(Hud[name]) == "function" then
			self:FitPanel(Hud[name])
			Hud[name] = unfitted(Hud[name])
		end
	end
	-- Keep every digit of a scaled counter on its panel's anchor.
	if type(Hud.DrawDigitsText) == "function" then
		local digits = Hud.DrawDigitsText
		pcall(setfenv, digits, fit.env)
		function Hud:DrawDigitsText(x, y, text, scale, warning)
			local previous = fit.zone
			local w, h = R3D.ScreenSize()
			if w > 0 and h > 0 then
				fit.zone = y < h / 2 and 2 or (x < w / 2 and 1 or 3)
			end
			local ok, err = pcall(digits, self, x, y, text, scale, warning)
			fit.zone = previous
			if not ok then error(err) end
		end
	end
	for _, f in pairs(Hud) do
		-- Engine functions stored in Hud have no environment to change.
		if type(f) == "function" then pcall(setfenv, f, fit.env) end
	end
	if Game and type(Game.PostRender) == "function" then pcall(setfenv, Game.PostRender, fit.env) end
end

--------------------------------------------------------- statistics panel
-- The statistics of a level (its end, the held scoreboard, the chapter map)
-- are rows spaced by the font's height around the middle of the screen, but the
-- panel behind them is fixed on the 1024x768 grid. Its fonts have a fixed pixel
-- size, so on a low picture the rows leave the panel. These functions get a HUD
-- whose panel covers the rows and the line below them; the font gives way only
-- when the rows do not fit the screen.
fit.panel = fit.panel or {}
local panel = fit.panel

-- The font size for this picture, the rows' top and bottom and the hint's height.
function panel.measure()
	local w, h = R3D.ScreenSize()
	if panel.w == w and panel.h == h then return panel.size end
	local s = h / 768
	HUD.SetFont("timesbd", 22)
	local hint = HUD.GetTextHeight()
	local size, top, bottom = 26, 0, h
	while true do
		HUD.SetFont("timesbd", size)
		local th = HUD.GetTextHeight()
		local fh = th + 8 * s
		top, bottom = h / 2 - fh * 7, h / 2 + fh * 8 - 8 * w / 768 + th
		if (top >= 12 * s and bottom <= h - hint - 12 * s) or size <= 12 then break end
		size = size - 1
	end
	panel.w, panel.h, panel.size = w, h, size
	panel.top, panel.bottom, panel.hint = top, bottom, hint
	return size
end

panel.HUD = panel.HUD or setmetatable({
	DrawBorder = function(...)
		if arg[1] == 100 and arg[3] == 824 and arg[4] == 560 and (arg[2] == 118 or arg[2] == 128) then
			panel.measure()
			local s = panel.h / 768
			local top = math.min(arg[2] * s, panel.top - 10 * s)
			local bottom = math.max((arg[2] + 560) * s, panel.bottom + 10 * s)
			-- Only the end of a level has the "press fire" line.
			if arg[2] == 118 then bottom = panel.h end
			arg[2] = math.max(top, 0) / s
			arg[4] = math.min(bottom, panel.h) / s - arg[2]
		end
		return HUD.DrawBorder(unpack(arg))
	end,
	SetFont = function(...)
		if arg[2] == 26 then arg[2] = panel.measure() end
		return HUD.SetFont(unpack(arg))
	end,
	PrintXY = function(...)
		if arg[8] == 26 then
			arg[8] = panel.measure()
		elseif arg[8] == 22 and panel.h and arg[2] >= panel.h - 30 then
			-- "Press fire" and its shadow stand 30 and 29 pixels above the edge.
			arg[2] = arg[2] - math.max(0, panel.hint + 8 * panel.h / 768 - 30)
		end
		return HUD.PrintXY(unpack(arg))
	end,
}, { __index = function(t, k) return HUD[k] end })

function PortMenu:FitPanel(f)
	if type(f) ~= "function" then return end
	local base = getfenv(f)
	if type(base) ~= "table" or rawget(base, "HUD") == panel.HUD then return end
	pcall(setfenv, f, setmetatable({ HUD = panel.HUD }, { __index = base, __newindex = base }))
end
PortMenu:FitHud()
if type(Hud) == "table" then PortMenu:FitPanel(Hud.RenderSPStats) end
PortMenu:FitPanel(Hud_RenderLevelStats)
if type(EndLevel) == "table" then PortMenu:FitPanel(EndLevel.PostRender) end

------------------------------------------------- multiplayer player model
-- The player model of the multiplayer options is drawn over the whole screen
-- at a fixed horizontal field of view, while its frame is stretched from
-- 1024x768. On a 20:9 screen the model is 1.7 times too tall for the frame.
-- Moving the camera back and sideways by the same factor (the model stands at
-- the world's origin) gives it the 4:3 height and place in the frame, with
-- the original viewing angle and without distortion.
function PortMenu.PreviewCamera(x, y, z, tx, ty, tz, w, h)
	local r = (w / h) / (4 / 3)
	local fx, fy, fz = tx - x, ty - y, tz - z
	local length = math.sqrt(fx * fx + fy * fy + fz * fz)
	local side = math.sqrt(fx * fx + fz * fz)
	if not (r > 1.02) or side < 0.001 then return x, y, z, tx, ty, tz end
	-- The offset across the screen (rx, 0, rz) and into it; the height stays.
	local rx, rz = -fz / side, fx / side
	local across = -(x * rx + z * rz) * (r - 1)
	local depth = -(x * fx + y * fy + z * fz) / (length * length) * (r - 1)
	local dx, dy, dz = -across * rx - depth * fx, -depth * fy, -across * rz - depth * fz
	return x + dx, y + dy, z + dz, tx + dx, ty + dy, tz + dz
end

function PortMenu:FitPlayerModel()
	local render = PainMenu.RenderPlayerModel
	if type(render) ~= "function" or type(CAM) ~= "table" then return end
	local x, y, z
	local camera = setmetatable({
		SetPos = function(px, py, pz)
			x, y, z = px, py, pz
			return CAM.SetPos(px, py, pz)
		end,
		LookAt = function(tx, ty, tz)
			local w, h = R3D.ScreenSize()
			if x and type(w) == "number" and type(h) == "number" and w > 0 and h > 0 then
				x, y, z, tx, ty, tz = PortMenu.PreviewCamera(x, y, z, tx, ty, tz, w, h)
				CAM.SetPos(x, y, z)
				x = nil
			end
			return CAM.LookAt(tx, ty, tz)
		end,
	}, { __index = CAM })
	local base = getfenv(render)
	pcall(setfenv, render, setmetatable({ CAM = camera }, { __index = base, __newindex = base }))
end
PortMenu:FitPlayerModel()

------------------------------------------------- servers of another version
-- A server of another game version refuses the connection with "the server is
-- version 'X'". The port takes the server's version for that connection and
-- joins once more, so 1.64 servers stay open when newer scripts (the fix
-- compilation's 1.65/1.66) are in use, and the other way round. No setting.
PortMenu.baseVersion = PortMenu.baseVersion or PK_VERSION
if type(PainMenu_MultiplayerErrorCallback) == "function" and not PortMenu.ErrorCallback then
	PortMenu.ErrorCallback = PainMenu_MultiplayerErrorCallback
	PainMenu_MultiplayerErrorCallback = function(mtype, desc)
		local _, _, server = string.find(desc or "", "server is version '([^']+)'")
		if server and server ~= PK_VERSION and not PortMenu.versionRetry and PainMenu.host then
			PortMenu.versionRetry = true
			PK_VERSION = server
			Game.LevelStarted = false
			PortMenu:Send("rejoin")   -- the port calls PortMenu:Rejoin() on the next frame
			return
		end
		return PortMenu.ErrorCallback(mtype, desc)
	end
end
if type(PainMenu.JoinServer) == "function" and not PortMenu.JoinServer then
	PortMenu.JoinServer = PainMenu.JoinServer
	PainMenu.JoinServer = function(self, public, spectator)
		PortMenu.versionRetry = false
		PK_VERSION = PortMenu.baseVersion
		return PortMenu.JoinServer(self, public, spectator)
	end
end
-- Internet server list. Community servers registered themselves at GameSpy and later
-- OpenSpy; both are gone, and these servers do not report to UniSpy, so the master's
-- answer can be empty while they run. The page also asks them directly, as Favorites
-- does: the engine lists only those that answer. Checked 2026-12-19.
PortMenu.communityServers = {
	{ "212.42.38.178", 3455 },   -- PlayGround
	{ "212.42.38.178", 3456 },   -- PG Duel
}
function PortMenu:AddCommunityServers()
	if not self.internetList then return end
	for _, server in ipairs(self.communityServers) do
		PMENU.AddServerToList(server[1], server[2])
	end
end
if type(PainMenu.AddServerList) == "function" and not PortMenu.AddServerList then
	PortMenu.AddServerList = PainMenu.AddServerList
	PainMenu.AddServerList = function(self, name, item)
		PortMenu.internetList = not item.lanOnly and not item.favorites
		PortMenu.AddServerList(self, name, item)
		PortMenu:AddCommunityServers()
	end
	PortMenu.RefreshServerList = PainMenu.RefreshServerList
	PainMenu.RefreshServerList = function(self)
		PortMenu.RefreshServerList(self)
		PortMenu:AddCommunityServers()
	end
end
function PortMenu:Rejoin()
	local m = PainMenu
	if not m.host then return end
	PMENU.Activate(false)
	Game:Print("Connecting to: " .. m.host .. ", port: " .. m.port .. " as version " .. PK_VERSION)
	if PMENU.JoinServer(m.playerName, m.passwd, m.speed, m.host, m.port, m.public, m.spectator) == false then
		PortMenu.ErrorCallback(1, "Cannot connect to server " .. m.host)
	end
end

----------------------------------------------------------- Options > Android
function PortMenu:BuildRates(displayHz)
	local vals, names, fps = {}, {}, {}
	local screen = L("Screen", "Экран",
		"Bildschirm", "Écran", "Schermo", "Pantalla", "Obrazovka", "Ekran")
	local fpsWord = L("fps", "кадр/с",
		"FPS", "i/s", "FPS", "FPS", "FPS", "kl./s")
	local function usable(n)
		return type(n) == "number" and n == n and n > -1e9 and n < 1e9
	end
	-- A missing or unusable refresh keeps the fixed list. Fractions need a real panel.
	local hz = 0
	if usable(displayHz) and displayHz > 0 and displayHz <= 1000 then hz = displayHz end
	local function listed(v)
		for i = 1, table.getn(vals) do if vals[i] == v then return true end end
	end
	-- mode "fraction": this row wins over a later fixed rate with the same number,
	-- and a stored fixed cap moves onto the sentinel. "fixed" loses only to those
	-- sentinels. Follow is a different choice from the same number of frames, so
	-- it never replaces a stored 60/90/120.
	local function add(v, n, label, mode)
		if not usable(n) then return end
		for i = 1, table.getn(vals) do
			local same = math.abs(fps[i] - n) < 0.1
			local fractional = vals[i] == -2 or vals[i] == -3
			if same and (mode == "fraction" or (mode == "fixed" and fractional)) then
				if usable(Cfg.PortFpsCap) and Cfg.PortFpsCap == v then Cfg.PortFpsCap = vals[i] end
				return
			end
		end
		table.insert(vals, v); table.insert(names, label); table.insert(fps, n)
	end
	if hz > 0 then
		add(-2, hz / 2, string.format("%s / 2 (%.1f)", screen, hz / 2), "fraction")
		add(-3, hz / 3, string.format("%s / 3 (%.1f)", screen, hz / 3), "fraction")
	end
	add(0, hz > 0 and hz or 0, L("Follow screen", "По экрану",
		"Wie Bildschirm", "Selon l’écran", "Come lo schermo", "Según pantalla", "Podle obrazovky", "Według ekranu"), "follow")
	local fixed = { 30, 45, 60, 90, 120 }
	for i = 1, table.getn(fixed) do add(fixed[i], fixed[i], string.format("%d %s", fixed[i], fpsWord), "fixed") end
	add(1000, 1000000, L("Off", "Нет",
		"Aus", "Désactivé", "No", "No", "Vypnuto", "Wył."), "off")
	local cap = Cfg.PortFpsCap
	-- An unusable stored cap used to reach string.format and abort Sync, which left
	-- the row at its placeholder (Follow only) and hid 1/2 and 1/3.
	if usable(cap) and cap >= 1 and cap <= 1000 and not listed(cap) then
		-- "fixed" drops this row when it is the same number as 1/2 or 1/3, and
		-- moves the stored cap onto that sentinel. 72 on a 144 Hz panel is not
		-- one of the preset buttons, but it is still Screen / 2.
		add(cap, cap, string.format("%.1f %s", cap, fpsWord), "fixed")
	elseif (cap == -2 or cap == -3) and not listed(cap) then
		local divisor = cap == -2 and 2 or 3
		local basis = hz > 0 and hz or 60
		add(cap, basis / divisor, string.format("%s / %d (%.1f)", screen, divisor, basis / divisor), "keep")
	end
	return vals, names
end

function PortMenu:Sync(touchVisible, displayHz)
	if touchVisible ~= nil then Cfg.PortTouchVisible = touchVisible == true or touchVisible == 1 end
	if type(displayHz) == "number" and displayHz > 0 then self.displayHz = displayHz end
	if PortOptions and PortOptions.items and PortOptions.items.FpsCap then
		local item = PortOptions.items.FpsCap
		local open = PainMenu and PainMenu.currScreen == PortOptions
		-- The player may have selected a value without leaving this page yet.
		local selected = Cfg.PortFpsCap
		if open and type(item.values) == "table" and type(item.currValue) == "number" then
			selected = item.values[item.currValue] or selected
		end
		local hz = self.displayHz
		local previousCap = Cfg.PortFpsCap
		-- Lua 5.0 counts 0 as true, so `hz or 60` used to pass a stored 0 through
		-- and BuildRates then skipped both fractions.
		if type(hz) ~= "number" or not (hz > 0) then hz = 0 end
		item.values, item.visible = self:BuildRates(hz)
		if open then
			-- A refresh change can remove a duplicate fixed row or move every
			-- following index. Keep the pending selection and update the live
			-- native label without rebuilding unrelated controls on the page.
			local index, half, third
			for i = 1, table.getn(item.values) do
				local v = item.values[i]
				if v == selected then index = i end
				if v == -2 then half = i elseif v == -3 then third = i end
			end
			if not index and type(selected) == "number" and hz > 0 then
				if math.abs(selected - hz / 2) < 0.1 then index = half
				elseif math.abs(selected - hz / 3) < 0.1 then index = third end
			end
			if not index then
				for i = 1, table.getn(item.values) do
					if item.values[i] == Cfg.PortFpsCap then index = i; break end
				end
			end
			if index then
				item.currValue = index
				if PMENU and type(PMENU.ChangeTextButtonExValue) == "function" then
					PMENU.ChangeTextButtonExValue("FpsCap", item.visible[index])
				end
			end
		end
		-- BuildRates may replace a fixed cap by an equal fractional mode. Keep
		-- Java's saved choice and frame pacing in sync with the displayed mode.
		if previousCap ~= Cfg.PortFpsCap and (Cfg.PortFpsCap == -2 or Cfg.PortFpsCap == -3) then
			self:Send("set/fpsCap=" .. string.format("%d", Cfg.PortFpsCap))
			self:Send("apply")
		end
	end
end

local restart = L("Takes effect after the game restarts", "Применяется после перезапуска игры",
	"Wirksam nach einem Neustart des Spiels", "Appliqué au redémarrage du jeu", "Si applica al riavvio del gioco", "Se aplica al reiniciar el juego", "Projeví se po restartu hry", "Zadziała po ponownym uruchomieniu")
PortOptions = {
	bgStartFrame = { 120, 243, 268 },
	bgEndFrame   = { 180, 267, 291 },

	fontBigSize = 30,
	sliderWidth = 300,

	backAction = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PainMenu:ActivateScreen(OptionsMenu)",

	items =
	{
		PictureBorder =
		{
			type = MenuItemTypes.Border,
			x = 100,
			y = 80,
			width = 824,
			-- Bottom stays above the touch frame at y = 345. Reset color is y = 300.
			height = 262,
		},

		RenderScale =
		{
			type = MenuItemTypes.Slider,
			text = L("World scale", "Масштаб мира",
				"Weltauflösung", "Échelle du monde", "Scala del mondo", "Escala del mundo", "Měřítko světa", "Skala świata"),
			desc = restart,
			option = "PortRenderScale",
			minValue = 25,
			maxValue = 100,
			x = 140,
			y = 105,
			action = "",
		},

		UIPercent =
		{
			type = MenuItemTypes.Slider,
			text = L("Interface", "Интерфейс",
				"Oberfläche", "Interface", "Interfaccia", "Interfaz", "Rozhraní", "Interfejs"),
			desc = restart,
			option = "PortUIPercent",
			minValue = 100,
			maxValue = 150,
			x = 140,
			y = 150,
			action = "",
		},

		FsrWorld =
		{
			type = MenuItemTypes.Checkbox,
			text = L("FSR1: world", "FSR1: мир",
				"FSR1: Welt", "FSR1 : monde", "FSR1: mondo", "FSR1: mundo", "FSR1: svět", "FSR1: świat"),
			desc = restart,
			option = "PortFsrWorld",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 200,
			action = "",
			align = MenuAlign.Left,
		},

		FsrUi =
		{
			type = MenuItemTypes.Checkbox,
			text = L("FSR1: interface", "FSR1: интерфейс",
				"FSR1: Oberfläche", "FSR1 : interface", "FSR1: interfaccia", "FSR1: interfaz", "FSR1: rozhraní", "FSR1: interfejs"),
			desc = restart,
			option = "PortFsrUi",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 200,
			action = "",
			align = MenuAlign.Right,
		},

		FpsCap =
		{
			type = MenuItemTypes.TextButtonEx,
			text = L("Frame limit", "Лимит кадров",
				"FPS-Limit", "Limite d’images/s", "Limite FPS", "Límite de FPS", "Limit FPS", "Limit FPS"),
			desc = L("Highest frame rate; a faster screen does not raise it. Off: no limit, for benchmarks",
				"Наибольшая частота кадров; более быстрый экран её не меняет. Нет: без лимита, для бенчмарка",
				"Maximale Bildrate, auch bei schnellerem Display. Aus: unbegrenzt für Benchmarks.", "Cadence maximale, même avec un écran plus rapide. Désactivé : illimité pour les tests.", "Frequenza massima, anche su schermi più veloci. No: illimitata per i benchmark.", "FPS máximos, incluso en pantallas más rápidas. No: sin límite, para pruebas.", "Nejvyšší snímková frekvence i na rychlejším displeji. Vypnuto: bez limitu pro testy.", "Maksymalna liczba klatek, także na szybszym ekranie. Wył.: bez limitu do testów."),
			option = "PortFpsCap",
			values = { 0 },
			visible = { L("Follow screen", "По экрану",
				"Wie Bildschirm", "Selon l’écran", "Come lo schermo", "Según pantalla", "Podle obrazovky", "Według ekranu") },
			x = -1,
			y = 255,
			action = "",
			align = MenuAlign.Left,
		},

		-- Width * 100 + height of the picture; 0 is the whole screen (PortAspect.java).
		Aspect =
		{
			type = MenuItemTypes.TextButtonEx,
			text = L("Format", "Формат",
				"Format", "Format", "Formato", "Formato", "Formát", "Format"),
			desc = L("Proportions of the picture, with black bars beside it. Takes effect after the game restarts",
				"Соотношение сторон картинки, по краям чёрные полосы. Применяется после перезапуска игры",
				"Seitenverhältnis des Bildes mit schwarzen Rändern. Wirksam nach einem Neustart des Spiels",
				"Proportions de l’image, avec des bandes noires. Appliqué au redémarrage du jeu",
				"Proporzioni dell’immagine, con bande nere. Si applica al riavvio del gioco",
				"Proporciones de la imagen, con bandas negras. Se aplica al reiniciar el juego",
				"Poměr stran obrazu s černými pruhy. Projeví se po restartu hry",
				"Proporcje obrazu z czarnymi pasami. Zadziała po ponownym uruchomieniu"),
			option = "PortAspect",
			values = { 0, 403, 504, 302, 1610, 1609, 1809, 2109 },
			visible = { L("Screen", "Экран",
				"Bildschirm", "Écran", "Schermo", "Pantalla", "Obrazovka", "Ekran"),
				"4:3", "5:4", "3:2", "16:10", "16:9", "18:9", "21:9" },
			x = -1,
			y = 255,
			action = "",
			align = MenuAlign.Right,
		},

		ResetColor =
		{
			text = L("Reset color", "Сброс цвета",
				"Farbe zurücksetzen", "Réinitialiser la couleur", "Reimposta colore", "Restablecer color", "Obnovit barvy", "Reset koloru"),
			desc = L("Neutral picture: contrast 0.5, gamma 1, brightness 0.5",
				"Нейтральная картинка: контраст 0.5, гамма 1, яркость 0.5",
				"Neutrales Bild: Kontrast 0.5, Gamma 1, Helligkeit 0.5",
				"Image neutre : contraste 0.5, gamma 1, luminosité 0.5",
				"Immagine neutra: contrasto 0.5, gamma 1, luminosità 0.5",
				"Imagen neutra: contraste 0.5, gamma 1, brillo 0.5",
				"Neutrální obraz: kontrast 0.5, gama 1, jas 0.5",
				"Neutralny obraz: kontrast 0.5, gamma 1, jasność 0.5"),
			x = -1,
			y = 300,
			align = MenuAlign.Left,
			action = "PortMenu:ResetColor()",
		},

		RestoreColor =
		{
			text = L("Restore color", "Вернуть цвет",
				"Farbe zurückholen", "Rétablir la couleur", "Ripristina colore", "Restaurar color", "Vrátit barvy", "Przywróć kolor"),
			desc = L("Puts back the contrast, gamma and brightness from before Reset color",
				"Возвращает контраст, гамму и яркость, которые были до сброса цвета",
				"Stellt Kontrast, Gamma und Helligkeit von vor dem Zurücksetzen wieder her",
				"Rétablit le contraste, le gamma et la luminosité d'avant la réinitialisation",
				"Ripristina contrasto, gamma e luminosità precedenti al ripristino",
				"Restaura el contraste, la gamma y el brillo de antes de restablecer",
				"Vrátí kontrast, gamu a jas z doby před obnovením",
				"Przywraca kontrast, gammę i jasność sprzed resetu koloru"),
			x = -1,
			y = 300,
			align = MenuAlign.Right,
			visible = false,
			action = "PortMenu:RestoreColor()",
		},

		TouchBorder =
		{
			type = MenuItemTypes.Border,
			x = 100,
			y = 345,
			width = 824,
			height = 295,
		},

		TouchVisible =
		{
			type = MenuItemTypes.Checkbox,
			text = L("On-screen controls", "Кнопки на экране",
				"Bildschirmsteuerung", "Commandes à l’écran", "Comandi su schermo", "Controles en pantalla", "Ovládání na obrazovce", "Sterowanie ekranowe"),
			desc = L("Touch controls during play", "Сенсорное управление во время игры",
				"Touch-Steuerung im Spiel", "Commandes tactiles en jeu", "Comandi touch durante il gioco", "Controles táctiles durante la partida", "Dotykové ovládání při hraní", "Sterowanie dotykowe w grze"),
			option = "PortTouchVisible",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 360,
			action = "",
			align = MenuAlign.Left,
		},

		TouchLeft =
		{
			type = MenuItemTypes.Checkbox,
			text = L("Left-handed", "Левша",
				"Linkshändig", "Mode gaucher", "Modalità mancini", "Modo zurdo", "Pro leváky", "Tryb leworęczny"),
			desc = L("Mirrors the stick and the combat buttons", "Меняет местами стик и боевые кнопки",
				"Vertauscht Stick und Kampftasten", "Inverse le stick et les boutons de combat", "Scambia lo stick e i pulsanti di combattimento", "Intercambia la palanca y los botones de combate", "Prohodí páčku a bojová tlačítka", "Zamienia miejscami drążek i przyciski walki"),
			option = "PortTouchLeft",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 360,
			action = "",
			align = MenuAlign.Right,
		},

		TouchLook =
		{
			type = MenuItemTypes.Slider,
			text = L("Look speed", "Обзор",
				"Blicktempo", "Vitesse du regard", "Velocità visuale", "Velocidad de cámara", "Rychlost rozhlížení", "Szybkość rozglądania"),
			desc = L("How far the camera turns for a finger's drag", "Насколько поворачивается камера за движение пальца",
				"Bestimmt, wie weit eine Fingerbewegung die Kamera dreht.", "Distance de rotation de la caméra quand vous glissez le doigt.", "Quanto ruota la visuale quando scorri con il dito.", "Cuánto gira la cámara al deslizar el dedo.", "O kolik se kamera natočí při tažení prstem.", "Jak daleko obraca się kamera przy przesunięciu palca."),
			option = "PortTouchLook",
			minValue = 20,
			maxValue = 300,
			x = 140,
			y = 410,
			action = "",
		},

		TouchOpacity =
		{
			type = MenuItemTypes.Slider,
			text = L("Button look", "Яркость кнопок",
				"Tastendeckkraft", "Opacité des boutons", "Opacità dei pulsanti", "Opacidad de botones", "Krytí tlačítek", "Krycie przycisków"),
			desc = L("How solid the buttons are drawn", "Насколько плотно нарисованы кнопки",
				"Legt die allgemeine Deckkraft der Tasten fest.", "Règle l’opacité générale des boutons.", "Regola l’opacità generale dei pulsanti.", "Ajusta la opacidad general de los botones.", "Nastaví celkové krytí tlačítek.", "Ustawia ogólne krycie przycisków."),
			option = "PortTouchOpacity",
			minValue = 20,
			maxValue = 100,
			x = 140,
			y = 455,
			action = "",
		},

		TouchScale =
		{
			type = MenuItemTypes.Slider,
			text = L("Button size", "Размер кнопок",
				"Tastengröße", "Taille des boutons", "Dimensione pulsanti", "Tamaño de botones", "Velikost tlačítek", "Rozmiar przycisków"),
			desc = L("Size of the combat buttons and the stick", "Размер боевых кнопок и стика",
				"Größe der Kampftasten und des Sticks", "Taille des boutons de combat et du stick", "Dimensione dei pulsanti di combattimento e dello stick", "Tamaño de la palanca y los botones de combate", "Velikost bojových tlačítek a páčky", "Rozmiar przycisków walki i drążka"),
			option = "PortTouchScale",
			minValue = 65,
			maxValue = 160,
			x = 140,
			y = 500,
			action = "",
		},

		TouchInvertY =
		{
			type = MenuItemTypes.Checkbox,
			text = L("Invert look", "Инверсия обзора",
				"Blickrichtung umkehren", "Inverser le regard", "Inverti visuale", "Invertir cámara", "Obrátit rozhlížení", "Odwróć rozglądanie"),
			desc = L("A drag up looks down", "Движение пальца вверх наклоняет взгляд вниз",
				"Nach oben wischen lenkt den Blick nach unten.", "Glisser vers le haut fait regarder vers le bas.", "Scorri verso l’alto per guardare in basso.", "Desliza hacia arriba para mirar hacia abajo.", "Tažením nahoru se díváte dolů.", "Ruch palcem w górę kieruje widok w dół."),
			option = "PortTouchInvertY",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 545,
			action = "",
			align = MenuAlign.Left,
		},

		TouchStaticStick =
		{
			type = MenuItemTypes.Checkbox,
			text = L("Fixed stick", "Стик на месте",
				"Fester Stick", "Stick fixe", "Stick fisso", "Palanca fija", "Pevná páčka", "Stały drążek"),
			desc = L("The stick stays where it is drawn instead of following the thumb",
				"Стик остаётся на месте, а не следует за пальцем",
				"Der Stick bleibt an seiner Position, auch wenn der Daumen sich bewegt.", "Le stick reste à sa place quand le pouce bouge.", "Lo stick rimane nella sua posizione quando muovi il pollice.", "La palanca se queda en su sitio aunque muevas el pulgar.", "Páčka zůstává na místě i při pohybu palce.", "Drążek pozostaje na miejscu mimo ruchu kciuka."),
			option = "PortTouchStaticStick",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 545,
			action = "",
			align = MenuAlign.Right,
		},

		TouchAcceleration =
		{
			type = MenuItemTypes.Checkbox,
			text = L("Look acceleration", "Ускорение обзора",
				"Blickbeschleunigung", "Accélération du regard", "Accelerazione visuale", "Aceleración de cámara", "Zrychlení rozhlížení", "Przyspieszenie rozglądania"),
			desc = L("A quick swipe turns further than a slow one", "Быстрый жест поворачивает дальше медленного",
				"Schnelles Wischen dreht die Kamera weiter als langsames Wischen.", "Un geste rapide fait tourner davantage la caméra.", "Uno scorrimento rapido ruota di più la visuale.", "Un deslizamiento rápido gira más la cámara que uno lento.", "Rychlé přejetí otočí kameru více než pomalé.", "Szybkie przesunięcie obraca kamerę dalej niż powolne."),
			option = "PortTouchAcceleration",
			valueOn = true,
			valueOff = false,
			x = -1,
			y = 590,
			action = "",
			align = MenuAlign.Left,
		},

		EditLayout =
		{
			text = L("Arrange buttons", "Расстановка кнопок",
				"Tasten anordnen", "Placer les boutons", "Disponi i pulsanti", "Colocar botones", "Rozmístit tlačítka", "Rozmieść przyciski"),
			desc = L("Move, resize and set the opacity of each touch control",
				"Перемещение, размер и прозрачность отдельных кнопок",
				"Position, Größe und Deckkraft jedes Touch-Elements ändern.", "Déplacez et redimensionnez chaque commande et réglez son opacité.", "Sposta, ridimensiona e regola l’opacità di ogni comando touch.", "Mueve, cambia el tamaño y ajusta la opacidad de cada control táctil.", "Přesouvejte ovládací prvky a upravujte jejich velikost a krytí.", "Przesuwaj elementy sterowania i zmieniaj ich rozmiar oraz krycie."),
			x = -1,
			y = 590,
			align = MenuAlign.Right,
			action = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PortMenu:Send('edit_layout')",
		},


		Restart =
		{
			text = L("Restart the game", "Перезапустить игру",
				"Spiel neu starten", "Redémarrer le jeu", "Riavvia il gioco", "Reiniciar el juego", "Restartovat hru", "Uruchom grę ponownie"),
			desc = L("Applies scales and FSR. Unsaved progress is lost.",
				"Применяет масштаб и FSR. Несохранённый прогресс будет потерян.",
				"Übernimmt Skalierung und FSR. Ungespeicherter Fortschritt geht verloren.", "Applique les échelles et le FSR. La progression non sauvegardée sera perdue.", "Applica scala e FSR. I progressi non salvati andranno persi.", "Aplica la escala y el FSR. Se perderá el progreso sin guardar.", "Použije měřítko a FSR. Neuložený postup se ztratí.", "Stosuje skalę i FSR. Niezapisane postępy przepadną."),
			-- Item descriptions share the footer below this row.
			x = 925,
			y = 655,
			align = MenuAlign.Right,
			action = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PortMenu:Send('restart')",
		},
	}
}
if PortMenu:HasColorBackup() then PortOptions.items.RestoreColor.visible = true end

PortAdvancedOptions = {
	bgStartFrame = { 120, 243, 268 }, bgEndFrame = { 180, 267, 291 },
	fontBigSize = 30, sliderWidth = 300,
	backAction = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PainMenu:ActivateScreen(PortOptions)",
	items = {
		HudScale = { type = MenuItemTypes.Slider, text = L("HUD size", "Размер интерфейса игры",
			"HUD-Größe", "Taille du HUD", "Dimensione HUD", "Tamaño del HUD", "Velikost HUDu", "Rozmiar HUD-u"), desc = L("Size of the gameplay HUD", "Размер игрового интерфейса",
			"Größe der HUD-Anzeigen im Spiel", "Taille des infos affichées en jeu", "Dimensione dell’interfaccia in partita", "Tamaño del HUD durante la partida", "Velikost herních ukazatelů", "Rozmiar elementów HUD-u w grze"), option = "PortHudScale", minValue = 65, maxValue = 140, x = 140, y = 125, action = "" },
		PlayerFov = { type = MenuItemTypes.TextButtonEx, text = L("Player field of view", "Угол обзора игрока",
			"Sichtfeld", "Champ de vision", "Campo visivo", "Campo de visión", "Zorné pole", "Pole widzenia"), desc = L("Default keeps the game's original 95 degree view", "По умолчанию сохраняется исходный угол 95 градусов",
			"Standard behält das ursprüngliche Sichtfeld von 95 Grad bei.", "Par défaut, le jeu garde son champ de vision d’origine de 95 degrés.", "Predefinito mantiene il campo visivo originale di 95 gradi.", "Por defecto mantiene los 95 grados originales del juego.", "Výchozí volba ponechá původních 95 stupňů.", "Domyślne zachowuje oryginalny kąt 95 stopni."), option = "PortPlayerFov", values = { 0, 60, 70, 80, 90, 95, 100, 110, 120, 130 }, visible = { L("Default", "По умолчанию",
			"Standard", "Par défaut", "Predefinito", "Por defecto", "Výchozí", "Domyślne"), "60", "70", "80", "90", "95", "100", "110", "120", "130" }, x = -1, y = 185, action = "", align = MenuAlign.Left },
		WeaponFov = { type = MenuItemTypes.TextButtonEx, text = L("Weapon field of view", "Угол обзора оружия",
			"Waffen-Sichtfeld", "Champ de vision de l’arme", "Campo visivo arma", "Campo de visión del arma", "Zorné pole zbraně", "Pole widzenia broni"), desc = L("Default keeps the game's original weapon view", "По умолчанию сохраняется исходный вид оружия",
			"Standard behält die ursprüngliche Waffenansicht bei.", "Par défaut, le jeu garde la vue d’origine de l’arme.", "Predefinito mantiene la visuale originale dell’arma.", "Por defecto mantiene la vista original del arma.", "Výchozí volba ponechá původní pohled na zbraň.", "Domyślne zachowuje oryginalny widok broni."), option = "PortWeaponFov", values = { 0, 45, 55, 65, 75, 85, 95, 105, 115, 130 }, visible = { L("Default", "По умолчанию",
			"Standard", "Par défaut", "Predefinito", "Por defecto", "Výchozí", "Domyślne"), "45", "55", "65", "75", "85", "95", "105", "115", "130" }, x = -1, y = 245, action = "", align = MenuAlign.Left },
		GyroMode = { type = MenuItemTypes.TextButtonEx, text = L("Gyroscope", "Гироскоп",
			"Gyroskop", "Gyroscope", "Giroscopio", "Giroscopio", "Gyroskop", "Żyroskop"), desc = "", option = "PortGyroMode", values = { 0, 1, 2, 3, 4 }, visible = { L("Off", "Нет",
			"Aus", "Désactivé", "No", "No", "Vypnuto", "Wył."), L("Aim", "Прицел",
			"Zielen", "Visée", "Mira", "Apuntar", "Míření", "Celowanie"), L("Fire", "Стрельба",
			"Feuern", "Tir", "Fuoco", "Disparar", "Střelba", "Strzelanie"), L("Aim or fire", "Прицел или стрельба",
			"Zielen oder feuern", "Visée ou tir", "Mira o fuoco", "Apuntar o disparar", "Míření nebo střelba", "Celowanie lub strzelanie"), L("Always", "Всегда",
			"Immer", "Toujours", "Sempre", "Siempre", "Vždy", "Zawsze") }, x = -1, y = 305, action = "", align = MenuAlign.Left },
		GyroSensitivity = { type = MenuItemTypes.Slider, text = L("Gyroscope sensitivity", "Чувствительность гироскопа",
			"Gyroskop-Empfindlichkeit", "Sensibilité du gyroscope", "Sensibilità giroscopio", "Sensibilidad del giroscopio", "Citlivost gyroskopu", "Czułość żyroskopu"), desc = "", option = "PortGyroPct", minValue = 10, maxValue = 300, x = 140, y = 365, action = "" },
		Cheats = { type = MenuItemTypes.Checkbox, text = L("Enable cheats", "Разрешить читы",
			"Cheats erlauben", "Activer les codes de triche", "Abilita i trucchi", "Activar trucos", "Povolit cheaty", "Włącz kody"), desc = "", option = "PortCheats", valueOn = true, valueOff = false, x = -1, y = 425, action = "", align = MenuAlign.Left },
		AutoJump = { type = MenuItemTypes.TextButtonEx, text = L("Auto-jump", "Автопрыжок",
			"Automatisch springen", "Saut automatique", "Salto automatico", "Salto automático", "Automatické skákání", "Automatyczne skakanie"),
			desc = L("Double tap toggles repeat; tap again to stop. Hold repeats while pressed.", "Двойной тап включает повтор; тап выключает. Удержание повторяет прыжки, пока нажата кнопка.",
				"Doppeltippen schaltet Wiederholen ein; Tippen stoppt. Halten wiederholt beim Drücken.", "Deux appuis activent le saut répété ; un appui l’arrête. Maintenir répète pendant l’appui.", "Tocca due volte per ripetere; tocca per fermare. Tieni premuto per ripetere durante la pressione.", "Dos toques activan la repetición; otro la detiene. Mantener repite mientras pulsas.", "Dvojité klepnutí zapne opakování; další je vypne. Podržení opakuje skoky při stisku.", "Podwójne stuknięcie włącza powtarzanie; kolejne wyłącza. Przytrzymanie powtarza skoki podczas naciskania."),
			option = "PortAutoJump", values = { 0, 1, 2 }, visible = {
				L("Off", "Нет", "Aus", "Désactivé", "No", "No", "Vypnuto", "Wył."),
				L("Double tap", "Двойной тап", "Doppeltippen", "Deux appuis", "Doppio tocco", "Doble toque", "Dvojité klepnutí", "Podwójne stuknięcie"),
				L("Hold", "Удержание", "Halten", "Maintenir", "Tieni premuto", "Mantener", "Podržení", "Przytrzymanie") },
			x = -1, y = 485, action = "", align = MenuAlign.Left },
	}
}

local saveOptions = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); "

PortWeaponOptions = {
	bgStartFrame = { 120, 243, 268 }, bgEndFrame = { 180, 267, 291 },
	fontBigSize = 30,
	backAction = saveOptions .. "PainMenu:ActivateScreen(PortAdvancedOptions)",
	items = {
		Tap = {
			type = MenuItemTypes.TextButtonEx, option = "PortWeaponTap",
			text = L("Tap weapon button", "Касание кнопки оружия",
				"Waffentaste antippen", "Toucher le bouton d’arme", "Tocco sul pulsante arma", "Tocar el botón de arma", "Klepnutí na tlačítko zbraně", "Dotknięcie przycisku broni"),
			desc = L("Last weapon cycles forward until you have used a second weapon",
				"Если вы ещё не сменили оружие, будет выбрано следующее",
				"Letzte Waffe wählt die nächste, bis du eine zweite benutzt hast.", "Arme précédente sélectionne l’arme suivante tant que vous n’en avez utilisé qu’une.", "Ultima arma passa alla successiva finché non usi una seconda arma.", "Última arma pasa a la siguiente hasta que uses una segunda arma.", "Volba Poslední zbraň přepíná vpřed, dokud nepoužijete druhou zbraň.", "Ostatnia broń przełącza na następną, dopóki nie użyjesz drugiej broni."),
			values = { 0, 1, 2 }, visible = { L("Off", "Нет",
				"Aus", "Désactivé", "No", "No", "Vypnuto", "Wył."), L("Last weapon", "Последнее оружие",
				"Letzte Waffe", "Dernière arme utilisée", "Ultima arma", "Última arma", "Poslední zbraň", "Ostatnia broń"), L("Next weapon", "Следующее оружие",
				"Nächste Waffe", "Arme suivante", "Arma successiva", "Arma siguiente", "Další zbraň", "Następna broń") },
			x = -1, y = 145, align = MenuAlign.Left, action = "",
		},
		Wheel = {
			type = MenuItemTypes.Checkbox, option = "PortWeaponWheel", valueOn = true, valueOff = false,
			text = L("Hold for weapon wheel", "Удержание для колеса оружия",
				"Halten für Waffenrad", "Maintenir pour la roue d’armes", "Tieni premuto per la ruota delle armi", "Mantener para abrir la rueda de armas", "Podržením otevřít kruh zbraní", "Przytrzymaj, aby otworzyć koło broni"),
			desc = L("Hold the weapon button, slide to a slot and lift. Release in the centre to cancel.",
				"Удерживайте кнопку оружия, сдвиньте палец к слоту и отпустите. Для отмены отпустите в центре.",
				"Waffentaste halten, zu einer Waffe wischen und loslassen. Zum Abbrechen in der Mitte loslassen.", "Maintenez le bouton d’arme, glissez vers un emplacement et relâchez. Relâchez au centre pour annuler.", "Tieni premuto il pulsante arma, scorri verso uno slot e rilascia. Rilascia al centro per annullare.", "Mantén pulsado el botón de arma, desliza a una ranura y suelta. Suelta en el centro para cancelar.", "Podržte tlačítko zbraně, přejeďte na políčko a pusťte. Puštěním uprostřed volbu zrušíte.", "Przytrzymaj przycisk broni, przesuń palec na pole i puść. Puść na środku, aby anulować."),
			x = -1, y = 215, align = MenuAlign.Left, action = "",
		},
		Swipe = {
			type = MenuItemTypes.Checkbox, option = "PortWeaponSwipe", valueOn = true, valueOff = false,
			text = L("Swipe to switch", "Смена оружия жестом",
				"Wischen zum Wechseln", "Changer d’arme par glissement", "Scorri per cambiare arma", "Deslizar para cambiar de arma", "Přepínání přejetím", "Zmieniaj broń gestem"),
			desc = L("Swipe left for the previous weapon or right for the next on the weapon button or ammo display",
				"Проведите влево или вправо по кнопке оружия или счётчику патронов для смены оружия",
				"Auf Waffentaste oder Munitionsanzeige nach links zur vorigen, nach rechts zur nächsten Waffe wischen.", "Sur le bouton d’arme ou les munitions, glissez à gauche pour l’arme précédente ou à droite pour la suivante.", "Scorri sul pulsante arma o sulle munizioni: a sinistra per l’arma precedente, a destra per la successiva.", "Desliza sobre el botón de arma o la munición: izquierda para la anterior, derecha para la siguiente.", "Přejeďte přes tlačítko zbraně nebo ukazatel munice doleva pro předchozí zbraň, doprava pro další.", "Przesuń palcem po przycisku broni lub liczniku amunicji w lewo, by wybrać poprzednią broń, lub w prawo, by wybrać następną."),
			x = -1, y = 285, align = MenuAlign.Left, action = "",
		},
		Buttons = {
			type = MenuItemTypes.Checkbox, option = "PortWeaponButtons", valueOn = true, valueOff = false,
			text = L("Previous / next buttons", "Кнопки смены оружия",
				"Tasten für Waffenwechsel", "Boutons précédent / suivant", "Pulsanti precedente / successiva", "Botones anterior / siguiente", "Tlačítka předchozí / další", "Przyciski poprzednia / następna"),
			desc = L("Show the cycle buttons placed in Arrange buttons", "Показывать стрелки, выбранные в расстановке кнопок",
				"Zeigt die unter Tasten anordnen platzierten Wechseltasten.", "Affiche les boutons de sélection placés dans Placer les boutons.", "Mostra i pulsanti di cambio posizionati in Disponi i pulsanti.", "Muestra los botones de cambio colocados en Colocar botones.", "Zobrazí tlačítka pro přepínání umístěná v nabídce Rozmístit tlačítka.", "Pokazuje przyciski zmiany broni ustawione w opcji Rozmieść przyciski."),
			x = -1, y = 355, align = MenuAlign.Left, action = "",
		},
	}
}

PortAdvancedOptions.items.WeaponControls = {
	text = L("Weapon switching", "Смена оружия",
		"Waffenwechsel", "Changement d’arme", "Cambio arma", "Cambio de arma", "Přepínání zbraní", "Zmiana broni"),
	desc = L("Choose what taps, holds and swipes do during play", "Выберите действия для касания, удержания и жестов",
		"Legt fest, was Antippen, Halten und Wischen im Spiel tun.", "Choisissez l’action des appuis courts, longs et des glissements en jeu.", "Scegli l’azione di tocchi, pressioni prolungate e scorrimenti in gioco.", "Elige qué hacen los toques, las pulsaciones largas y los deslizamientos.", "Zvolte akce pro klepnutí, podržení a přejetí během hry.", "Wybierz działanie dotknięć, przytrzymań i przesunięć w grze."),
	x = -1, y = 545, action = saveOptions .. "PainMenu:ActivateScreen(PortWeaponOptions)",
}

PortOptions.items.Advanced = {
	text = L("More settings", "Дополнительные настройки",
		"Weitere Einstellungen", "Autres réglages", "Altre impostazioni", "Más ajustes", "Další nastavení", "Więcej ustawień"),
	desc = L("HUD, field of view, gyro, cheats and weapon switching", "Интерфейс, угол обзора, гироскоп, читы и смена оружия",
		"HUD, Sichtfeld, Gyroskop, Cheats und Waffenwechsel", "HUD, champ de vision, gyroscope, triche et changement d’arme", "HUD, campo visivo, giroscopio, trucchi e cambio arma", "HUD, campo de visión, giroscopio, trucos y cambio de arma", "HUD, zorné pole, gyroskop, cheaty a přepínání zbraní", "HUD, pole widzenia, żyroskop, kody i zmiana broni"),
	x = -1, y = 655, action = saveOptions .. "PainMenu:ActivateScreen(PortAdvancedOptions)",
}

------------------------------------------------------------ gamepad buttons
-- Options > Controls > Gamepad: the game's own key binding widget for the pad.
-- The port names the pad's buttons as keys of the input system (pk_pad_names in
-- android_main.c) and gives the widget their presses while this page is open
-- (PhysicalInput.java). Cfg keeps the names; the port gets, for every button,
-- the number of its command: TouchInput's bit + 1, or a direction (33..36).
local menuText = TXT and TXT.Menu or {}
PortMenu.padButtons = { "PadA", "PadB", "PadX", "PadY", "PadLB", "PadRB", "PadLT", "PadRT",
	"PadBack", "PadStart", "PadL3", "PadR3", "PadUp", "PadDown", "PadLeft", "PadRight" }
PortMenu.padCommands = {
	{ menuText.MoveForward, "MoveForward", 33, "PadUp" },
	{ menuText.MoveBackward, "MoveBackward", 34, "PadDown" },
	{ menuText.StrafeLeft, "StrafeLeft", 35, "PadLeft" },
	{ menuText.StrafeRight, "StrafeRight", 36, "PadRight" },
	{ menuText.Jump, "Jump", 3, "PadA" },
	{ menuText.Fire, "Fire", 1, "PadRT" },
	{ menuText.AlternativeFire, "AlternativeFire", 2, "PadLT" },
	{ menuText.Zoom, "Zoom", 5, "PadX", "PadR3" },
	{ menuText.UseCards, "UseCards", 4, "PadB" },
	{ menuText.NextWeapon, "NextWeapon", 7, "PadRB", "PadY" },
	{ menuText.PreviousWeapon, "PreviousWeapon", 6, "PadLB" },
	{ menuText.Scoreboard, "Scoreboard", 9, "PadBack" },
	{ L("Game menu", "Меню игры", "Spielmenü", "Menu du jeu", "Menu di gioco", "Menú del juego", "Herní nabídka", "Menu gry"),
		"Menu", 8, "PadStart" },
	{ menuText.QuickSave, "QuickSave", 31 },
	{ menuText.QuickLoad, "QuickLoad", 32 },
}
for i = 1, 14 do
	table.insert(PortMenu.padCommands, { menuText["Weapon" .. i], "Weapon" .. i, 9 + i })
end
for _, row in ipairs({
	{ menuText.RocketJump, "RocketJump", 24 },
	{ menuText.ForwardRocketJump, "ForwardRocketJump", 25 },
	{ menuText.FireSwitch, "FireSwitch", 26 },
	{ menuText.FireBestCustom1, "FireBestWeapon1", 27 },
	{ menuText.FireBestCustom2, "FireBestWeapon2", 28 },
	{ menuText.SelectBestCustom1, "SelectBestWeapon1", 29 },
	{ menuText.SelectBestCustom2, "SelectBestWeapon2", 30 },
}) do table.insert(PortMenu.padCommands, row) end

function PortMenu:DefaultPad()
	for _, c in ipairs(self.padCommands) do
		Cfg["PadPrimary" .. c[2]] = c[4] or "None"
		Cfg["PadAlternative" .. c[2]] = c[5] or "None"
	end
	Cfg.PortPad = 1
end

function PortMenu:ApplyPad()
	local map = {}
	for _, c in ipairs(self.padCommands) do
		for _, kind in ipairs({ "PadPrimary", "PadAlternative" }) do
			local name = Cfg[kind .. c[2]]
			if name then map[name] = c[3] end
		end
	end
	for i, name in ipairs(self.padButtons) do
		self:Send("set/pad" .. (i - 1) .. "=" .. (map[name] or 0))
	end
	self:Send("apply")
end

function PortMenu:ResetPad()
	self:DefaultPad()
	self:ApplyPad()
	Cfg:Save()
	PainMenu:ActivateScreen(PortGamepad)
end

if Cfg.PortPad == nil then PortMenu:DefaultPad() end
PortMenu:ApplyPad()

if ControlsConfig and ControlsConfig.items and MenuItemTypes.ControlCfg then
	local padSave = "PainMenu:ApplySettings(); PortMenu:ApplyPad(); "
	local title = L("Gamepad", "Геймпад", "Gamepad", "Manette", "Gamepad", "Mando", "Gamepad", "Gamepad")
	local desc = L("Buttons of the gamepad", "Кнопки геймпада", "Tasten des Gamepads", "Boutons de la manette",
		"Pulsanti del gamepad", "Botones del mando", "Tlačítka gamepadu", "Przyciski gamepada")
	local keys = {}
	for i, c in ipairs(PortMenu.padCommands) do
		keys[i] = { c[1] or c[2], "PadPrimary" .. c[2], "PadAlternative" .. c[2] }
	end
	PortGamepad = {
		bgStartFrame = { 120, 243, 268 }, bgEndFrame = { 180, 267, 291 },
		menuWidth = 880, fontBigSize = 26,
		backAction = padSave .. "PainMenu:ActivateScreen(OptionsMenu)",
		items = {
			PadKeys = {
				text = "",
				desc = L("Choose a cell and press a gamepad button. Back cancels",
					"Выберите ячейку и нажмите кнопку геймпада. «Назад» отменяет выбор",
					"Feld wählen und eine Gamepad-Taste drücken. Zurück bricht ab",
					"Choisissez une case puis appuyez sur un bouton de la manette. Retour annule",
					"Scegli una casella e premi un pulsante del gamepad. Indietro annulla",
					"Elige una casilla y pulsa un botón del mando. Atrás cancela",
					"Vyberte políčko a stiskněte tlačítko gamepadu. Zpět volbu zruší",
					"Wybierz pole i naciśnij przycisk gamepada. Wstecz anuluje"),
				type = MenuItemTypes.ControlCfg,
				fontBigSize = 26,
				disabledColor = R3D and R3D.RGB and R3D.RGB(200, 200, 200) or nil,
				align = MenuAlign.Left,
				maxVisible = 12,
				keys = keys,
				action = "",
			},
			PadSticks = {
				text = L("Left stick: movement. Right stick: camera", "Левый стик: движение. Правый стик: обзор",
					"Linker Stick: Bewegung. Rechter Stick: Kamera", "Stick gauche : déplacement. Stick droit : caméra",
					"Stick sinistro: movimento. Stick destro: visuale", "Palanca izquierda: movimiento. Derecha: cámara",
					"Levá páčka: pohyb. Pravá páčka: kamera", "Lewy drążek: ruch. Prawy drążek: kamera"),
				desc = "",
				x = 80, y = 544, align = MenuAlign.Left, disabled = 1,
				disabledColor = R3D and R3D.RGB and R3D.RGB(200, 200, 200) or nil,
				action = "",
			},
			PadReset = {
				text = L("Default buttons", "Кнопки по умолчанию", "Standardtasten", "Boutons par défaut",
					"Pulsanti predefiniti", "Botones por defecto", "Výchozí tlačítka", "Domyślne przyciski"),
				desc = L("Puts back the original gamepad buttons", "Возвращает исходную раскладку кнопок геймпада",
					"Stellt die ursprüngliche Tastenbelegung wieder her", "Rétablit les boutons d’origine",
					"Ripristina i pulsanti originali", "Restaura los botones originales",
					"Vrátí původní rozložení tlačítek", "Przywraca pierwotny układ przycisków"),
				x = 80, y = 590, align = MenuAlign.Left, action = "PortMenu:ResetPad()",
			},
		},
	}
	-- The stock tabs above the list, each as the screens where it is not the open one show it.
	local function tab(from, names, prefix)
		if not (from and from.items) then return end
		for _, name in ipairs(names) do
			local source = from.items[name]
			if source then
				local copy = {}
				for k, v in pairs(source) do copy[k] = v end
				if copy.action and prefix then copy.action = prefix .. copy.action end
				PortGamepad.items[name] = copy
			end
		end
	end
	tab(MessagesConfig, { "GeneralSettings", "GeneralSettingsBorder", "AdvancedSettings", "AdvancedSettingsBorder",
		"WeaponsSettings", "WeaponsSettingsBorder" }, "PortMenu:ApplyPadPage(); ")
	tab(WeaponsConfig, { "MessagesSettings", "MessagesSettingsBorder" }, "PortMenu:ApplyPadPage(); ")
	tab(ControlsConfig, { "EmptyBorder" })
	function PortMenu:ApplyPadPage()
		PainMenu:ApplySettings()
		self:ApplyPad()
	end

	local function gamepadTab(screen, prefix, open)
		if not (screen and screen.items) then return end
		screen.items.PortGamepadBorder = { type = MenuItemTypes.Border,
			x = 748, y = open and 60 or 68, width = 226, height = open and 60 or 52 }
		screen.items.PortGamepad = { text = title, desc = desc,
			x = 861, y = open and 78 or 86, align = MenuAlign.Center,
			action = prefix .. "PainMenu:ActivateScreen(PortGamepad)",
			sndAccept = "menu/magicboard/card-take", fontBigSize = 26 }
	end
	gamepadTab(ControlsConfig, "PainMenu:ApplySettings(); PainMenu:ApplyControlSettings(); ")
	gamepadTab(WeaponsConfig, "PainMenu:ApplySettings(); ")
	gamepadTab(MessagesConfig, "PainMenu:ApplySettings(); ")
	gamepadTab(PortGamepad, padSave, true)

	-- The port sends pad buttons to the widget only on this page.
	if not PortMenu.ActivateScreen then
		PortMenu.ActivateScreen = PainMenu.ActivateScreen
		PainMenu.ActivateScreen = function(self, screen)
			local open = screen == PortGamepad
			if open ~= (PortMenu.padPage or false) then
				PortMenu.padPage = open
				PortMenu:Send(open and "pad_page_on" or "pad_page_off")
			end
			return PortMenu.ActivateScreen(self, screen)
		end
	end
end

-- Options: Controls, HUD, Sound, Video, Android, Credits.
local order = { "ConfigureControls", "ConfigureHUD", "SoundOptions", "VideoOptions", "PortOptions", "Credits" }
OptionsMenu.items.PortOptions = {
	text = "Android",
	desc = L("Port settings: picture, frame rate, touch controls", "Настройки порта: изображение, частота кадров, сенсорное управление",
		"Port-Einstellungen: Bild, Bildrate, Touch-Steuerung", "Réglages du port : image, cadence, commandes tactiles", "Impostazioni del port: grafica, FPS, comandi touch", "Ajustes del port: imagen, FPS, controles táctiles", "Nastavení portu: obraz, snímková frekvence a dotykové ovládání", "Ustawienia portu: obraz, liczba klatek, sterowanie dotykowe"),
	x = -1,
	y = 0,
			action = "PortMenu:Sync(); PainMenu:ActivateScreen(PortOptions)",
}
if CreditsMenu then
	OptionsMenu.items.Credits = {
		text = L("Credits", "Разработчики",
			"Mitwirkende", "Crédits", "Riconoscimenti", "Créditos", "Autoři", "Twórcy"),
		desc = L("Credits and developers", "Авторы и разработчики игры",
			"Mitwirkende und Entwickler", "Crédits et équipe de développement", "Riconoscimenti e sviluppatori", "Créditos y desarrolladores", "Autoři a vývojáři", "Autorzy i deweloperzy"),
		x = -1, y = 0, action = "PainMenu:ActivateScreen(CreditsMenu)",
	}
end
local y = 170
for i = 1, table.getn(order) do
	local item = OptionsMenu.items[order[i]]
	if item then
		item.y = y
		y = y + 80
	end
end

PortMenu.displayHz = value("displayHz", 60)
PortMenu:Sync()
-- The Java overlay follows the language that actually loaded, including fallback.
-- This order matches GameLanguage.java, including the legacy preference IDs.
local languageIds = { english = 1, russian = 2, czech = 3, french = 4,
    german = 5, italian = 6, polish = 7, spanish = 8 }
PortMenu:Send("set/uiLanguage=" .. (languageIds[language] or 1))
PortMenu:Send("apply")

