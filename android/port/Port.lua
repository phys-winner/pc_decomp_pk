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

local russian = Cfg.Language == "russian"
local function L(english, rus)
	if russian then return rus end
	return english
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
Cfg.HUDSize = PortMenu.baseHudSize * Cfg.PortHudScale / 100

local keys = {
	{ "renderScale", "PortRenderScale" }, { "uiPercent", "PortUIPercent" },
	{ "fsrWorld", "PortFsrWorld" }, { "fsrUi", "PortFsrUi" },
	{ "fpsCap", "PortFpsCap" },
	{ "touchVisible", "PortTouchVisible" }, { "touchLeft", "PortTouchLeft" },
	{ "touchLookPct", "PortTouchLook" }, { "touchOpacityPct", "PortTouchOpacity" },
	{ "touchScalePct", "PortTouchScale" }, { "touchInvertY", "PortTouchInvertY" },
	{ "touchStaticStick", "PortTouchStaticStick" }, { "touchAcceleration", "PortTouchAcceleration" },
	{ "weaponTap", "PortWeaponTap" }, { "weaponWheel", "PortWeaponWheel" },
	{ "weaponSwipe", "PortWeaponSwipe" }, { "weaponButtons", "PortWeaponButtons" },
	{ "hudScale", "PortHudScale" }, { "playerFov", "PortPlayerFov" }, { "weaponFov", "PortWeaponFov" },
	{ "gyroMode", "PortGyroMode" }, { "gyroPct", "PortGyroPct" }, { "cheats", "PortCheats" },
}

function PortMenu:Apply()
	for i = 1, table.getn(keys) do
		local v = Cfg[keys[i][2]]
		if v == true then v = 1 elseif v == false or v == nil then v = 0 end
		self:Send("set/" .. keys[i][1] .. "=" .. string.format("%d", v))
	end
	Cfg.HUDSize = self.baseHudSize * Cfg.PortHudScale / 100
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
		if name == "TPlayerHit.CProcess" then pcall(PortMenu.WrapHit, PortMenu, o) end
		return o
	end
end
if type(TPlayerHit) == "table" then pcall(PortMenu.WrapHit, PortMenu, TPlayerHit) end

local advanced = VideoOptions.items.AdvancedTab
if advanced and advanced.items and not advanced.items.PortDamageBlur then
	advanced.items.PortDamageBlur = {
		type = MenuItemTypes.Checkbox,
		text = L("Hit blur", "Размытие при ударе"),
		desc = L("Blurs the picture when a monster hits you; it costs frame rate",
			"Размывает изображение при ударе монстра; снижает частоту кадров"),
		option = "PortDamageBlur",
		valueOn = true,
		valueOff = false,
		x = -1,
		y = 542,
		action = "",
		align = MenuAlign.Left,
	}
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
	local u, s = w / 1024, h / 768
	if s >= u * 0.98 then return nil end
	local vw = mw / u
	if vw <= 0 or vw >= 900 then return nil end
	local c = x / u + vw / 2
	if c < 256 then return 1, w, u, s end
	if c > 768 then return 3, w, u, s end
	return 2, w, u, s
end

local function zone_x(zone, x, w, u, s)
	if zone == 1 then return x / u * s end
	if zone == 3 then return w - (1024 - x / u) * s end
	return w / 2 + (x / u - 512) * s
end

-- Lua 5.0 varargs keep the caller's argument count (arg.n): the engine tells
-- the variants of a call apart by it.
local function fitted(name, pivot)
	return function(...)
		local x, mw = arg[2], arg[4]
		if type(x) == "number" and type(mw) == "number" then
			local zone, w, u, s = hud_zone(x, mw)
			if zone then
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
		if type(Hud[name]) == "function" then Hud[name] = unfitted(Hud[name]) end
	end
	for _, f in pairs(Hud) do
		-- Engine functions stored in Hud have no environment to change.
		if type(f) == "function" then pcall(setfenv, f, fit.env) end
	end
	if Game and type(Game.PostRender) == "function" then pcall(setfenv, Game.PostRender, fit.env) end
end
PortMenu:FitHud()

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
	local function add(v, n, label)
		for i = 1, table.getn(vals) do
			if math.abs(fps[i] - n) < 0.1 then
				if Cfg.PortFpsCap == v then Cfg.PortFpsCap = vals[i] end
				return
			end
		end
		table.insert(vals, v); table.insert(names, label); table.insert(fps, n)
	end
	if displayHz > 0 then
		add(-2, displayHz / 2, string.format("%s / 2 (%.1f)", L("Screen", "Экран"), displayHz / 2))
		add(-3, displayHz / 3, string.format("%s / 3 (%.1f)", L("Screen", "Экран"), displayHz / 3))
	end
	add(0, displayHz, L("Follow screen", "По экрану"))
	local fixed = { 30, 45, 60, 90, 120 }
	for i = 1, table.getn(fixed) do add(fixed[i], fixed[i], string.format("%d %s", fixed[i], L("fps", "кадр/с"))) end
	add(1000, 1000000, L("Off", "Нет"))
	local found = false
	for i = 1, table.getn(vals) do if vals[i] == Cfg.PortFpsCap then found = true end end
	if not found then add(Cfg.PortFpsCap, Cfg.PortFpsCap, string.format("%.1f %s", Cfg.PortFpsCap, L("fps", "кадр/с"))) end
	return vals, names
end

function PortMenu:Sync(touchVisible, displayHz)
	if touchVisible ~= nil then Cfg.PortTouchVisible = touchVisible == true or touchVisible == 1 end
	if displayHz and displayHz > 0 then self.displayHz = displayHz end
	if PortOptions and PortOptions.items and PortOptions.items.FpsCap then
		PortOptions.items.FpsCap.values, PortOptions.items.FpsCap.visible = self:BuildRates(self.displayHz or 60)
	end
end

local restart = L("Takes effect after the game restarts", "Применяется после перезапуска игры")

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
			height = 250,
		},

		RenderScale =
		{
			type = MenuItemTypes.Slider,
			text = L("World scale", "Масштаб мира"),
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
			text = L("Interface", "Интерфейс"),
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
			text = L("FSR1: world", "FSR1: мир"),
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
			text = L("FSR1: interface", "FSR1: интерфейс"),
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
			text = L("Frame limit", "Лимит кадров"),
			desc = L("Highest frame rate; a faster screen does not raise it. Off: no limit, for benchmarks",
				"Наибольшая частота кадров; более быстрый экран её не меняет. Нет: без лимита, для бенчмарка"),
			option = "PortFpsCap",
			values = { 0 },
			visible = { L("Follow screen", "По экрану") },
			x = -1,
			y = 255,
			action = "",
			align = MenuAlign.Left,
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
			text = L("On-screen controls", "Кнопки на экране"),
			desc = L("Touch controls during play", "Сенсорное управление во время игры"),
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
			text = L("Left-handed", "Левша"),
			desc = L("Mirrors the stick and the combat buttons", "Меняет местами стик и боевые кнопки"),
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
			text = L("Look speed", "Обзор"),
			desc = L("How far the camera turns for a finger's drag", "Насколько поворачивается камера за движение пальца"),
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
			text = L("Button look", "Яркость кнопок"),
			desc = L("How solid the buttons are drawn", "Насколько плотно нарисованы кнопки"),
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
			text = L("Button size", "Размер кнопок"),
			desc = L("Size of the combat buttons and the stick", "Размер боевых кнопок и стика"),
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
			text = L("Invert look", "Инверсия обзора"),
			desc = L("A drag up looks down", "Движение пальца вверх наклоняет взгляд вниз"),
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
			text = L("Fixed stick", "Стик на месте"),
			desc = L("The stick stays where it is drawn instead of following the thumb",
				"Стик остаётся на месте, а не следует за пальцем"),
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
			text = L("Look acceleration", "Ускорение обзора"),
			desc = L("A quick swipe turns further than a slow one", "Быстрый жест поворачивает дальше медленного"),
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
			text = L("Arrange buttons", "Расстановка кнопок"),
			desc = L("Move and resize the touch controls", "Переместить кнопки и изменить их размер"),
			x = -1,
			y = 590,
			align = MenuAlign.Right,
			action = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PortMenu:Send('edit_layout')",
		},


		Restart =
		{
			text = L("Restart the game", "Перезапустить игру"),
			desc = L("Applies the scales and FSR; unsaved progress is lost",
				"Применяет масштаб и FSR; несохранённый прогресс будет потерян"),
			x = 640,
			y = 700,
			action = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PortMenu:Send('restart')",
		},
	}
}

PortAdvancedOptions = {
	bgStartFrame = { 120, 243, 268 }, bgEndFrame = { 180, 267, 291 },
	fontBigSize = 30, sliderWidth = 300,
	backAction = "PainMenu:ApplySettings(); PortMenu:Apply(); Cfg:Save(); PainMenu:ActivateScreen(PortOptions)",
	items = {
		HudScale = { type = MenuItemTypes.Slider, text = L("HUD size", "Размер интерфейса игры"), desc = L("Size of the gameplay HUD", "Размер игрового интерфейса"), option = "PortHudScale", minValue = 65, maxValue = 140, x = 140, y = 125, action = "" },
		PlayerFov = { type = MenuItemTypes.TextButtonEx, text = L("Player field of view", "Угол обзора игрока"), desc = L("Default keeps the game's original 95 degree view", "По умолчанию сохраняется исходный угол 95 градусов"), option = "PortPlayerFov", values = { 0, 60, 70, 80, 90, 95, 100, 110, 120, 130 }, visible = { L("Default", "По умолчанию"), "60", "70", "80", "90", "95", "100", "110", "120", "130" }, x = -1, y = 185, action = "", align = MenuAlign.Left },
		WeaponFov = { type = MenuItemTypes.TextButtonEx, text = L("Weapon field of view", "Угол обзора оружия"), desc = L("Default keeps the game's original weapon view", "По умолчанию сохраняется исходный вид оружия"), option = "PortWeaponFov", values = { 0, 45, 55, 65, 75, 85, 95, 105, 115, 130 }, visible = { L("Default", "По умолчанию"), "45", "55", "65", "75", "85", "95", "105", "115", "130" }, x = -1, y = 245, action = "", align = MenuAlign.Left },
		GyroMode = { type = MenuItemTypes.TextButtonEx, text = L("Gyroscope", "Гироскоп"), desc = "", option = "PortGyroMode", values = { 0, 1, 2, 3, 4 }, visible = { L("Off", "Нет"), L("Aim", "Прицел"), L("Fire", "Стрельба"), L("Aim or fire", "Прицел или стрельба"), L("Always", "Всегда") }, x = -1, y = 305, action = "", align = MenuAlign.Left },
		GyroSensitivity = { type = MenuItemTypes.Slider, text = L("Gyroscope sensitivity", "Чувствительность гироскопа"), desc = "", option = "PortGyroPct", minValue = 10, maxValue = 300, x = 140, y = 365, action = "" },
		Cheats = { type = MenuItemTypes.Checkbox, text = L("Enable cheats", "Разрешить читы"), desc = "", option = "PortCheats", valueOn = true, valueOff = false, x = -1, y = 425, action = "", align = MenuAlign.Left },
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
			text = L("Tap weapon button", "Касание кнопки оружия"),
			desc = L("Last weapon cycles forward until you have used a second weapon",
				"Если вы ещё не сменили оружие, будет выбрано следующее"),
			values = { 0, 1, 2 }, visible = { L("Off", "Нет"), L("Last weapon", "Последнее оружие"), L("Next weapon", "Следующее оружие") },
			x = -1, y = 145, align = MenuAlign.Left, action = "",
		},
		Wheel = {
			type = MenuItemTypes.Checkbox, option = "PortWeaponWheel", valueOn = true, valueOff = false,
			text = L("Hold for weapon wheel", "Удержание для колеса оружия"),
			desc = L("Hold the weapon button, slide to a slot and lift. Release in the centre to cancel.",
				"Удерживайте кнопку оружия, сдвиньте палец к слоту и отпустите. Для отмены отпустите в центре."),
			x = -1, y = 215, align = MenuAlign.Left, action = "",
		},
		Swipe = {
			type = MenuItemTypes.Checkbox, option = "PortWeaponSwipe", valueOn = true, valueOff = false,
			text = L("Swipe to switch", "Смена оружия жестом"),
			desc = L("Swipe left for the previous weapon or right for the next on the weapon button or ammo display",
				"Проведите влево или вправо по кнопке оружия или счётчику патронов для смены оружия"),
			x = -1, y = 285, align = MenuAlign.Left, action = "",
		},
		Buttons = {
			type = MenuItemTypes.Checkbox, option = "PortWeaponButtons", valueOn = true, valueOff = false,
			text = L("Previous / next buttons", "Кнопки смены оружия"),
			desc = L("Show the cycle buttons placed in Arrange buttons", "Показывать стрелки, выбранные в расстановке кнопок"),
			x = -1, y = 355, align = MenuAlign.Left, action = "",
		},
	}
}

PortAdvancedOptions.items.WeaponControls = {
	text = L("Weapon switching", "Смена оружия"),
	desc = L("Choose what taps, holds and swipes do during play", "Выберите действия для касания, удержания и жестов"),
	x = -1, y = 485, action = saveOptions .. "PainMenu:ActivateScreen(PortWeaponOptions)",
}

PortOptions.items.Advanced = {
	text = L("More settings", "Дополнительные настройки"),
	desc = L("HUD, field of view, gyro, cheats and weapon switching", "Интерфейс, угол обзора, гироскоп, читы и смена оружия"),
	x = -1, y = 655, action = saveOptions .. "PainMenu:ActivateScreen(PortAdvancedOptions)",
}

-- Options: Controls, HUD, Sound, Video, Android, Credits.
local order = { "ConfigureControls", "ConfigureHUD", "SoundOptions", "VideoOptions", "PortOptions", "Credits" }
OptionsMenu.items.PortOptions = {
	text = "Android",
	desc = L("Port settings: picture, frame rate, touch controls", "Настройки порта: изображение, частота кадров, сенсорное управление"),
	x = -1,
	y = 0,
			action = "PortMenu:Sync(); PainMenu:ActivateScreen(PortOptions)",
}
if CreditsMenu then
	OptionsMenu.items.Credits = {
		text = L("Credits", "Разработчики"),
		desc = L("Credits and developers", "Авторы и разработчики игры"),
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

