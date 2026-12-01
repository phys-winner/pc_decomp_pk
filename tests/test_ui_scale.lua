-- The main Interface slider must affect the gameplay HUD, including at startup.
arg = {}
Cfg = { Language = "english", HUDSize = 1, Save = function() end }
PortValues = { uiPercent = 150, hudScale = 100 }
OptionsMenu = { items = {} }
VideoOptions = { items = {} }
MenuItemTypes = { TextButtonEx = 1, Border = 2, Slider = 3, Checkbox = 4 }
MenuAlign = { Left = 1, Right = 2 }
PainMenu = { ActivateScreen = function() end, ApplySettings = function() end }
local realOpen = io.open
io.open = function(name, mode)
	if string.sub(name, 1, 9) == "__port__/" then return nil end
	return realOpen(name, mode)
end
dofile("android/port/Port.lua")
assert(Cfg.HUDSize == 1.5, "saved Interface scale applies on startup")
assert(PortOptions.items.UIPercent.maxValue == 150)
for i, percent in {100, 125, 150} do
	Cfg.PortUIPercent = percent
	PortMenu:Apply()
	assert(Cfg.HUDSize == percent / 100, "Interface scales the gameplay HUD")
	PortMenu:Apply()
	assert(Cfg.HUDSize == percent / 100, "repeated Apply must not compound scaling")
end
Cfg.PortHudScale = 80
PortMenu:Apply()
assert(math.abs(Cfg.HUDSize - 1.2) < 0.0001, "advanced HUD adjustment multiplies the Interface scale")
io.open = realOpen
print("PASS Interface applies to HUD at startup/Apply through 150 without compounding")
