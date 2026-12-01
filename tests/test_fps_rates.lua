-- Frame-limit rows. Lua 5.0 or 5.1, from the project root.
-- 1/2 and 1/3 stay in the list. A fractional sentinel wins over the same fixed
-- number. Follow does not absorb a stored fixed cap. A bad cap or refresh
-- does not wipe the row.
arg = {}
Cfg = { Language = "english", HUDSize = 100, Save = function() end }
PortValues = { fpsCap = 60, displayHz = 60 }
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
io.open = realOpen

local function has(values, v)
	for i = 1, table.getn(values) do if values[i] == v then return true end end
end

local function label(values, visible, v)
	for i = 1, table.getn(values) do
		if values[i] == v then return visible[i] end
	end
end

local function rates(hz, cap)
	Cfg.PortFpsCap = cap
	local values, visible = PortMenu:BuildRates(hz)
	return values, visible, Cfg.PortFpsCap
end

local function expect(condition, name)
	if not condition then error(name) end
end

expect(PortMenu.displayHz == 60 and has(PortOptions.items.FpsCap.values, -2)
	and has(PortOptions.items.FpsCap.values, -3), "initial menu uses displayHz")

local function fixedList(values, skip30, skip45, skip60, skip90, skip120)
	expect(has(values, 0) and has(values, 1000), "follow and off")
	expect(skip30 or has(values, 30), "fixed 30")
	expect(skip45 or has(values, 45), "fixed 45")
	expect(skip60 or has(values, 60), "fixed 60")
	expect(skip90 or has(values, 90), "fixed 90")
	expect(skip120 or has(values, 120), "fixed 120")
end

local values, visible, cap = rates(60, 60)
expect(has(values, -2) and has(values, -3), "60 Hz keeps half and third")
expect(string.find(label(values, visible, -2), "/ 2"), "half label")
expect(string.find(label(values, visible, -3), "/ 3"), "third label")
expect(not has(values, 30) and has(values, 60), "half replaces 30 and follow does not replace 60")
expect(cap == 60, "stored 60 stays fixed on a 60 Hz panel")
fixedList(values, true, false, false, false, false)

values, visible, cap = rates(60, 30)
expect(cap == -2 and not has(values, 30), "stored 30 becomes half")

values, visible, cap = rates(90, 90)
expect(has(values, -2) and has(values, -3) and has(values, 60) and has(values, 90), "90 Hz rows")
expect(not has(values, 45) and not has(values, 30), "45 and 30 became fractions")
expect(cap == 90, "stored 90 stays fixed")

values, visible, cap = rates(90, 45)
expect(cap == -2, "stored 45 becomes half of 90")
values, visible, cap = rates(90, 30)
expect(cap == -3, "stored 30 becomes a third of 90")

values, visible, cap = rates(120, 60)
expect(cap == -2 and not has(values, 60) and has(values, 120) and has(values, -3), "120 Hz half replaces 60")
values, visible, cap = rates(120, 120)
expect(cap == 120 and has(values, 0) and has(values, 120), "stored 120 stays beside follow")

values, visible, cap = rates(144, 72)
expect(cap == -2 and has(values, -3), "144 Hz half is its own row")
expect(has(values, 30) and has(values, 45) and has(values, 60) and has(values, 90) and has(values, 120), "144 Hz keeps every fixed rate")
values, visible, cap = rates(144, 60)
expect(cap == 60 and has(values, -2) and has(values, -3), "144 Hz leaves a stored 60 fixed")

local function noFractions(hz, capIn)
	values, visible, cap = rates(hz, capIn)
	expect(not has(values, -2) and not has(values, -3), "no fractions without a panel")
	fixedList(values, false, false, false, false, false)
	for i = 1, table.getn(visible) do
		expect(not string.find(visible[i], "nan"), "no nan label")
	end
	expect(cap == capIn, "invalid refresh does not rewrite the cap")
end
noFractions(0, 60)
noFractions(-5, 60)

values, visible, cap = rates(nil, nil)
expect(has(values, 0) and has(values, 30) and not has(values, -2), "nil cap keeps the fixed list")
expect(cap == nil, "nil cap is left unset")
values = rates("bad", 60)
expect(not has(values, -2) and has(values, 60), "a non-number refresh uses the fixed list")

Cfg.PortFpsCap = -1
values = PortMenu:BuildRates(60)
expect(not has(values, -1) and has(values, -2), "unset cap is not a row")
Cfg.PortFpsCap = -4
values = PortMenu:BuildRates(60)
expect(not has(values, -4), "unknown sentinel is not a row")
Cfg.PortFpsCap = 15
values, visible, cap = rates(60, 15)
expect(cap == 15 and has(values, 15) and has(values, -2), "an in-range custom cap is appended")

PortMenu.displayHz = 144
PortMenu:Sync(nil, 0)
values = PortOptions.items.FpsCap.values
expect(has(values, -2) and string.find(label(values, PortOptions.items.FpsCap.visible, -2), "72.0"), "a non-positive sync keeps the known panel")
PortMenu.displayHz = 0
PortMenu:Sync()
values = PortOptions.items.FpsCap.values
expect(not has(values, -2) and has(values, 60), "stored 0 is not treated as a panel")
PortMenu:Sync(nil, 120)
values = PortOptions.items.FpsCap.values
expect(has(values, -2) and not has(values, 60), "sync rebuilds half of the new panel")

local sent = {}
PortMenu.Send = function(self, message) table.insert(sent, message) end
Cfg.PortFpsCap = 60
PortMenu:Sync(nil, 120)
expect(Cfg.PortFpsCap == -2 and sent[1] == "set/fpsCap=-2" and sent[2] == "apply",
	"deduplicated cap is applied to the pacing backend")
PortMenu:Sync(nil, 120)
expect(table.getn(sent) == 2, "an unchanged fractional cap is not sent again")

local function indexOf(values, wanted)
	for i = 1, table.getn(values) do if values[i] == wanted then return i end end
end

local shown = {}
PMENU = { ChangeTextButtonExValue = function(name, value) table.insert(shown, {name, value}) end }
local item = PortOptions.items.FpsCap
PainMenu.currScreen = nil
Cfg.PortFpsCap = -3
PortMenu:Sync(nil, 120)
item.currValue = indexOf(item.values, -3)
PainMenu.currScreen = PortOptions
PortMenu:Sync(nil, 60)
expect(item.values[item.currValue] == -3 and string.find(shown[table.getn(shown)][2], "20.0"),
	"an open page updates the native label when the display drops from 120 to 60")
expect(shown[table.getn(shown)][1] == "FpsCap" and Cfg.PortFpsCap == -3,
	"refreshing the label keeps the stored cap")

-- The native menu has a pending value until the player leaves the page. A
-- refresh change must not replace that value with the previously saved one.
PainMenu.currScreen = nil
PortMenu:Sync(nil, 60)
item.currValue = indexOf(item.values, 60)
PainMenu.currScreen = PortOptions
PortMenu:Sync(nil, 120)
expect(item.values[item.currValue] == -2 and string.find(shown[table.getn(shown)][2], "60.0"),
	"a pending 60 fps choice becomes the equal half-refresh row")
expect(Cfg.PortFpsCap == -3, "a pending menu choice does not overwrite the saved cap")

PainMenu.currScreen = nil
local shownBefore = table.getn(shown)
PortMenu:Sync(nil, 90)
expect(table.getn(shown) == shownBefore, "a closed page does not update a missing native item")

print("PASS fps rows, backend sync and live labels for changing refresh rates")
