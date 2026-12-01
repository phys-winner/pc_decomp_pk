-- Lua 5.0.2 host check for the upgrade color reset in android/port/Loader.lua.
-- Run from the repository root:
--   build/qa/user-bugs-20261130/lua50/lua50.exe tests/test_upgrade_loader.lua
local file = assert(io.open("android/port/Loader.lua", "rb"))
local loader = file:read("*a")
file:close()

function IsFinalBuild() return true end
function Inherit() end

local function contains(text, needle)
    return string.find(text, needle, 1, true) ~= nil
end

local function run(prefix, available)
    local snapshots = {}
    local asked = {}
    local saved = { gamma = 2, brightness = 0.75, contrast = 0.35 }
    function DoFile(name)
        if contains(name, "Main/Cfg.lua") then
            Cfg = {
                Save = function(self)
                    saved.gamma, saved.brightness, saved.contrast = self.Gamma, self.Brightness, self.Contrast
                end,
                Load = function(self)
                    self.Gamma = saved.gamma
                    self.Brightness = saved.brightness
                    self.Contrast = saved.contrast
                    self.Language = "russian"
                end
            }
        elseif contains(name, "Main/Languages.lua") then
            Cfg:Load()
            table.insert(snapshots, {Cfg.Gamma, Cfg.Brightness, Cfg.Contrast, Cfg.Language})
        end
    end
    FS = { File_Exist = function(name)
        table.insert(asked, name)
        return available
    end }
    assert(loadstring(prefix .. loader))()
    Cfg:Load()
    table.insert(snapshots, {Cfg.Gamma, Cfg.Brightness, Cfg.Contrast, Cfg.Language})
    return snapshots, asked
end

local function expect(snapshot, gamma, brightness, contrast, language, label)
    assert(snapshot[1] == gamma, label .. " gamma " .. tostring(snapshot[1]))
    assert(snapshot[2] == brightness, label .. " brightness " .. tostring(snapshot[2]))
    assert(snapshot[3] == contrast, label .. " contrast " .. tostring(snapshot[3]))
    assert(snapshot[4] == language, label .. " language " .. tostring(snapshot[4]))
end

local plain = "local launcherLanguage = \"ru\"\n"
local reset = plain .. "local upgradeResetColor = true\n"

local without, asked = run(plain, true)
assert(table.getn(without) == 2, "two loads")
expect(without[1], 2, 0.75, 0.35, "russian", "no flag first")
expect(without[2], 2, 0.75, 0.35, "russian", "no flag second")
assert(contains(asked[1], "Lang_Russian.txt"), asked[1])

local with = run(reset, true)
expect(with[1], 1, 0.5, 0.5, "russian", "flag first")
expect(with[2], 1, 0.5, 0.5, "russian", "flag second")
Cfg.Gamma = 2
Cfg:Save()
Cfg:Load()
expect({Cfg.Gamma, Cfg.Brightness, Cfg.Contrast, Cfg.Language}, 2, 0.5, 0.5, "russian", "saved adjustment survives another load")

local fallback = run(reset, false)
expect(fallback[1], 1, 0.5, 0.5, "english", "missing lang first")
expect(fallback[2], 1, 0.5, 0.5, "english", "missing lang second")

local untouched = run("local launcherLanguage = \"de\"\n", true)
expect(untouched[1], 2, 0.75, 0.35, "german", "german menu")
expect(untouched[2], 2, 0.75, 0.35, "german", "german menu again")

print("PASS upgrade loader")
