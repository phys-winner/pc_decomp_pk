-- Run with Lua 5.0 from the project root; execute the actual defaults and menu hook.
local f = assert(io.open("android/port/Port.lua", "r"))
local source = f:read("*a")
f:close()
assert(loadstring(source))
local start = assert(string.find(source, "-- Apply the new Bloom default once", 1, true))
local stop = assert(string.find(source, "------------------------------------------------------------ hit blur switch", start, true))
local policy = assert(loadstring(string.sub(source, start, stop - 1)))
local saves, warnings, applies = 0, 0, 0
Cfg = {Bloom = true, Save = function() saves = saves + 1 end}
PainMenu = {SetBloom = function() end}
VideoOptions = {items = {AdvancedTab = {items = {Bloom = {}}}}}
PortMenu = {Send = function(self, command)
    if command == "set/bloomWarning=1" then warnings = warnings + 1
    elseif command == "apply" then applies = applies + 1
    else error(command) end
end}
policy()
assert(Cfg.Bloom == false and Cfg.PortBloomDefaulted and saves == 1)
PainMenu:SetBloom()
assert(warnings == 0 and applies == 0)
local checked = false
PMENU = {IsItemChecked = function(name) assert(name == "Bloom"); return checked end}
local click = assert(loadstring(VideoOptions.items.AdvancedTab.items.Bloom.action))
click()
assert(warnings == 0)
checked = true
click()
assert(warnings == 1 and applies == 1)
Cfg.Bloom = true
PainMenu:SetBloom()
click()
assert(warnings == 1 and applies == 1)
policy()
assert(Cfg.Bloom == true and saves == 1)
PortMenu.bloomWarningSent = nil
Cfg.Bloom = false
PainMenu:SetBloom()
assert(warnings == 1)
Cfg.Bloom = true
PainMenu:SetBloom()
assert(warnings == 2 and applies == 2)
print("PASS Bloom defaults, saved choice, checkbox, presets and one notification per session")
