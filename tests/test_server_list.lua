-- Run with Lua 5.0 from the project root: known servers are asked on the Internet list only.
local file = assert(io.open("android/port/Port.lua", "rb"))
local source = file:read("*a")
file:close()
local first = assert(string.find(source, "-- Internet server list.", 1, true))
local last = assert(string.find(source, "function PortMenu:Rejoin()", first, true))
local block = assert(loadstring(string.sub(source, first, last - 1)))
local calls = {}
PMENU = { AddServerToList = function(ip, port) table.insert(calls, ip .. ":" .. port) end }
PortMenu = {}
PainMenu = {
	AddServerList = function(self, name, item) assert(self == PainMenu and item); table.insert(calls, "create " .. name) end,
	RefreshServerList = function(self) assert(self == PainMenu); table.insert(calls, "refresh") end,
}
block()
block()   -- a second load must not wrap again
local function take() local r = table.concat(calls, ","); calls = {}; return r end
local known = "212.42.38.178:3455,212.42.38.178:3456"
PainMenu:AddServerList("ServerList", { lanOnly = false })
assert(take() == "create ServerList," .. known)
PainMenu:RefreshServerList()
assert(take() == "refresh," .. known)
for _, item in ipairs({ { lanOnly = true }, { favorites = true } }) do
	PainMenu:AddServerList("ServerList", item)
	PainMenu:RefreshServerList()
	assert(take() == "create ServerList,refresh")
end
print("PASS known servers are asked on the Internet list only, installs once")
