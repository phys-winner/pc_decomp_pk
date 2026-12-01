-- Reset color stays idle until the player uses it. Lua 5.0, from the project root.
-- The save loop matches Main/Cfg.lua Cfg:Save (scalars and array tables).
local saves = 0
local ramp = {}
local shown = 0
local shownAt = nil

CfgFile = "build/qa/user-bugs-20261130/color-reset-save.ini"
os.remove(CfgFile)
local function saveCfg(self)
	saves = saves + 1
	local f = io.open(CfgFile, "w")
	if not f then return end
	local sorted = {}
	for i, o in self do table.insert(sorted, { i, o }) end
	table.sort(sorted, function(a, b) return a[1] < b[1] end)
	for i, v in sorted do
		if string.sub(v[1], 1, 1) ~= "_" and (type(v[2]) == "string" or type(v[2]) == "number" or type(v[2]) == "boolean") then
			local val = v[2]
			if type(v[2]) == "string" then val = string.format("%q", v[2]) end
			if type(v[2]) == "boolean" then
				if v[2] == true then val = "true" else val = "false" end
			end
			f:write("Cfg." .. v[1] .. " = " .. val .. "\n")
		end
		if type(v[2]) == "table" then
			local tab = v[2]
			f:write("Cfg." .. v[1] .. " = {")
			for n = 1, table.getn(tab) do
				local val = tab[n]
				if type(val) == "string" or type(val) == "number" or type(val) == "boolean" then
					if type(val) == "string" then val = string.format("%q", val) end
					if type(val) == "boolean" then
						if val == true then val = "true" else val = "false" end
					end
					f:write(val .. ",")
				end
			end
			f:write("}\n")
		end
	end
	io.close(f)
end

local function expect(condition, name)
	if not condition then error(name) end
end

local function boot(language)
	PortMenu = nil
	ramp = {}
	shown = 0
	shownAt = nil
	saves = 0
	Cfg = {
		Language = language, HUDSize = 100, Bloom = false, Resolution = "1040X480",
		Contrast = 0.35, Gamma = 2, Brightness = 0.75,
		PortDefaults = 1, PortEaxDefaulted = true, PortBloomDefaulted = true,
		Messages = { "kept" },
		Save = saveCfg,
	}
	OptionsMenu = { items = {} }
	VideoOptions = { items = { GeneralTab = { items = {
		Gamma = { currValue = 2 },
		Brightness = { currValue = 0.75 },
		Contrast = { currValue = 0.35 },
	} } } }
	MenuItemTypes = { TextButtonEx = 1, Border = 2, Slider = 3, Checkbox = 4, TextButton = 5 }
	MenuAlign = { Left = 1, Right = 2 }
	PainMenu = {
		currScreen = OptionsMenu,
		ActivateScreen = function(self, screen)
			shown = shown + 1
			shownAt = { Cfg.Contrast, Cfg.Gamma, Cfg.Brightness, screen }
			self.currScreen = screen
		end,
		ApplySettings = function() end,
	}
	R3D = { SetContrastGammaAndBrightness = function(contrast, gamma, brightness)
		table.insert(ramp, contrast)
		table.insert(ramp, gamma)
		table.insert(ramp, brightness)
	end }
	local visibility = {}
	PMENU = { SetItemVisibility = function(name, show) visibility[name] = show end }
	local realOpen = io.open
	io.open = function(name, mode)
		if string.sub(name, 1, 9) == "__port__/" then return nil end
		return realOpen(name, mode)
	end
	dofile("android/port/Port.lua")
	io.open = realOpen
	return visibility
end

local labels = {
	{ "english", "Reset color", "Restore color", "Neutral picture: contrast 0.5, gamma 1, brightness 0.5" },
	{ "russian", "Сброс цвета", "Вернуть цвет", "Нейтральная картинка: контраст 0.5, гамма 1, яркость 0.5" },
	{ "german", "Farbe zurücksetzen", "Farbe zurückholen", "Neutrales Bild: Kontrast 0.5, Gamma 1, Helligkeit 0.5" },
	{ "french", "Réinitialiser la couleur", "Rétablir la couleur", "Image neutre : contraste 0.5, gamma 1, luminosité 0.5" },
	{ "italian", "Reimposta colore", "Ripristina colore", "Immagine neutra: contrasto 0.5, gamma 1, luminosità 0.5" },
	{ "spanish", "Restablecer color", "Restaurar color", "Imagen neutra: contraste 0.5, gamma 1, brillo 0.5" },
	{ "czech", "Obnovit barvy", "Vrátit barvy", "Neutrální obraz: kontrast 0.5, gama 1, jas 0.5" },
	{ "polish", "Reset koloru", "Przywróć kolor", "Neutralny obraz: kontrast 0.5, gamma 1, jasność 0.5" },
}

for i = 1, table.getn(labels) do
	local row = labels[i]
	boot(row[1])
	expect(ramp[1] == nil and saves == 0 and Cfg.Gamma == 2 and Cfg.Contrast == 0.35 and Cfg.Brightness == 0.75, "startup leaves " .. row[1])
	expect(PortOptions.items.ResetColor.text == row[2], "reset label " .. row[1])
	expect(PortOptions.items.RestoreColor.text == row[3], "restore label " .. row[1])
	expect(PortOptions.items.ResetColor.desc == row[4], "reset desc " .. row[1])
	expect(PortOptions.items.ResetColor.action == "PortMenu:ResetColor()", "reset action")
	expect(PortOptions.items.RestoreColor.action == "PortMenu:RestoreColor()", "restore action")
end

boot("english")
local border = PortOptions.items.PictureBorder
local touch = PortOptions.items.TouchBorder
local reset = PortOptions.items.ResetColor
local restore = PortOptions.items.RestoreColor
expect(border.y + border.height < touch.y, "picture frame stays above the touch frame")
expect(reset.y == 300 and restore.y == 300, "color actions share the free picture row")
expect(reset.y > PortOptions.items.FpsCap.y and reset.y + 30 <= border.y + border.height, "reset row fits in the picture frame")
expect(reset.align == MenuAlign.Left and restore.align == MenuAlign.Right, "pair uses the existing left and right columns")
expect(restore.visible == false, "restore stays hidden until a backup exists")
expect(not PortMenu:HasColorBackup(), "no backup before the action")

local click = assert(loadstring(PortOptions.items.ResetColor.action))
click()
expect(table.getn(ramp) == 3 and ramp[1] == 0.5 and ramp[2] == 1 and ramp[3] == 0.5, "apply order is contrast, gamma, brightness")
expect(Cfg.Contrast == 0.5 and Cfg.Gamma == 1 and Cfg.Brightness == 0.5, "neutral values")
expect(Cfg.Resolution == "1040X480" and Cfg.Bloom == false and Cfg.Messages[1] == "kept", "other settings stay")
expect(Cfg.PortColorPrevContrast == 0.35 and Cfg.PortColorPrevGamma == 2 and Cfg.PortColorPrevBrightness == 0.75 and Cfg.PortColorPrev == 1, "previous triple kept")
expect(saves == 1, "reset saves")
expect(shown == 0, "android page does not rebuild the video screen")
local items = VideoOptions.items.GeneralTab.items
expect(items.Contrast.currValue == 0.5 and items.Gamma.currValue == 1 and items.Brightness.currValue == 0.5, "slider values follow Cfg")
expect(PortOptions.items.RestoreColor.visible == true, "restore becomes available")

local chunk = assert(loadfile(CfgFile))
local env = { Cfg = {} }
setfenv(chunk, env)
chunk()
expect(env.Cfg.Contrast == 0.5 and env.Cfg.Gamma == 1 and env.Cfg.Brightness == 0.5, "saved neutral triple")
expect(env.Cfg.PortColorPrevContrast == 0.35 and env.Cfg.PortColorPrevGamma == 2 and env.Cfg.PortColorPrevBrightness == 0.75, "saved previous triple")
expect(env.Cfg.Resolution == "1040X480" and env.Cfg.Bloom == false and env.Cfg.Language == "english", "saved other scalars")
expect(env.Cfg.Messages[1] == "kept", "saved other table")

click()
expect(Cfg.PortColorPrevGamma == 2 and Cfg.Gamma == 1 and table.getn(ramp) == 6, "resetting neutral keeps the backup")
Cfg.Gamma = 4
click()
expect(Cfg.PortColorPrevGamma == 4 and Cfg.PortColorPrevContrast == 0.5 and Cfg.Gamma == 1,
	"reset after another adjustment remembers the latest values")

PainMenu.currScreen = VideoOptions
items.Gamma.currValue = 4
local undo = loadstring(PortOptions.items.RestoreColor.action)
undo()
expect(Cfg.Contrast == 0.5 and Cfg.Gamma == 4 and Cfg.Brightness == 0.5, "restore returns the latest previous triple")
expect(ramp[10] == 0.5 and ramp[11] == 4 and ramp[12] == 0.5, "restore uses the same argument order")
expect(not PortMenu:HasColorBackup() and Cfg.PortColorPrev == nil and Cfg.PortColorPrevGamma == nil, "backup is consumed")
expect(shown == 1 and shownAt[1] == 0.5 and shownAt[2] == 4 and shownAt[3] == 0.5 and shownAt[4] == VideoOptions, "open video screen is rebuilt from the restored triple")
expect(items.Gamma.currValue == 4 and items.Contrast.currValue == 0.5 and items.Brightness.currValue == 0.5, "shown sliders match")
expect(PortOptions.items.RestoreColor.visible == false, "restore hides after use")
expect(Cfg.Resolution == "1040X480" and Cfg.Messages[1] == "kept", "restore leaves other settings")
local calls = table.getn(ramp)
undo()
expect(table.getn(ramp) == calls and Cfg.Gamma == 4, "second restore is a no-op")

Cfg.Contrast, Cfg.Gamma, Cfg.Brightness = 0.5, 1, 0.5
click()
expect(not PortMenu:HasColorBackup() and Cfg.Gamma == 1, "neutral picture is not stored as a backup")

Cfg.Contrast, Cfg.Gamma, Cfg.Brightness = 0.2, 0 / 0, 0.2
click()
expect(not PortMenu:HasColorBackup() and Cfg.Gamma == 1 and Cfg.Contrast == 0.5, "a non-finite value is not stored")

Cfg.Contrast, Cfg.Gamma, Cfg.Brightness = 0.2, "2", 0.2
local before = saves
click()
expect(not PortMenu:HasColorBackup() and Cfg.Gamma == 1, "a non-numeric value is replaced and not stored")
expect(saves == before + 1, "an explicit reset still saves")

Cfg.Contrast, Cfg.Gamma, Cfg.Brightness = 0.5, 1, 0.5
Cfg.PortColorPrevContrast, Cfg.PortColorPrevGamma, Cfg.PortColorPrevBrightness = 0.35, 2, 0.75
Cfg.PortColorPrev = 1
PortMenu = nil
ramp = {}
saves = 0
dofile("android/port/Port.lua")
expect(table.getn(ramp) == 0 and saves == 0 and Cfg.Gamma == 1, "a stored backup does not reset at startup")
expect(PortOptions.items.RestoreColor.visible == true, "a stored backup shows restore on the next menu")
expect(Cfg.PortColorPrevGamma == 2 and Cfg.Resolution == "1040X480", "startup keeps the backup and other settings")

os.remove(CfgFile)
print("PASS color reset stays idle, applies in order, saves and restores")
