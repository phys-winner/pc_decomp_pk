-- Run with Lua 5.0 from the project root. An optional argument supplies the packaged Port.lua.
local file = assert(io.open("android/port/Loader.lua", "rb"))
local loader = file:read("*a")
file:close()
local port = arg[1] or "android/port/Port.lua"
local packaged = arg[1] ~= nil

function IsFinalBuild() return true end
function Inherit() end

local cases = {
    { "en", "English", 1, "Frame limit" },
    { "ru", "Russian", 2, "Лимит кадров" },
    { "cs", "Czech", 3, "Limit FPS" },
    { "fr", "French", 4, "Limite d’images/s" },
    { "de", "German", 5, "FPS-Limit" },
    { "it", "Italian", 6, "Limite FPS" },
    { "pl", "Polish", 7, "Limit FPS" },
    { "es", "Spanish", 8, "Límite de FPS" },
}
if packaged then
    cases[2][4] = "\203\232\236\232\242 \234\224\228\240\238\226"
    cases[4][4] = "Limite d'images/s"
    cases[8][4] = "L\237mite de FPS"
end

local function start(launcher, available, expected, modLanguage)
    local prefix = string.format("local launcherLanguage = %q\n", launcher)
    -- Simulate stale inputs from a pre-migration profile and overlay.
    gameLanguageChoice = 5
    local textLanguage
    local loads = 0
    local checked = {}
    function DoFile(name)
        if name == "../Data/LScripts/Main/Cfg.lua" then
            Cfg = {
                HUDSize = 100, PortDefaults = true, PortEaxDefaulted = true, PortBloomDefaulted = true,
                Save = function() end,
                Load = function(self)
                    loads = loads + 1
                    self.Language = "config.ini"
                    self._PortLanguage = 5
                end
            }
        elseif name == "../Data/LScripts/Main/Languages.lua" then
            Cfg:Load()
            textLanguage = Cfg.Language
        end
    end
    FS = { File_Exist = function(name)
        local _, _, tableName = string.find(name, "^%.%./Data/LScripts/Main/Lang_(%a+)%.txt$")
        assert(tableName)
        table.insert(checked, tableName)
        return available
    end }
    assert(loadstring(prefix .. loader))()
    assert(textLanguage == string.lower(expected[2]), tostring(textLanguage))

    PortMenu = nil
    PortValues = {}
    OptionsMenu = { items = {} }
    VideoOptions = { items = {} }
    MenuItemTypes = { TextButtonEx = 1, Border = 2, Slider = 3, Checkbox = 4 }
    MenuAlign = { Left = 1, Right = 2 }
    PainMenu = { ActivateScreen = function() end, ApplySettings = function() end }

    local sent = {}
    local open = io.open
    io.open = function(name, mode)
        local _, _, setting = string.find(name, "^__port__/(.+)$")
        if not setting then return open(name, mode) end
        assert(not string.find(setting, "^set/gameLanguage="))
        table.insert(sent, setting)
    end
    if modLanguage ~= nil then Cfg.Language = modLanguage or nil end
    dofile(port)
    assert(PortOptions.items.Language == nil)
    local fps = PortOptions.items.FpsCap.text
    assert(fps == expected[4], fps)
    local reported = false
    for i, setting in ipairs(sent) do
        if string.find(setting, "^set/uiLanguage=") then
            assert(not reported and setting == "set/uiLanguage=" .. expected[3])
            assert(sent[i + 1] == "apply")
            reported = true
        end
    end
    assert(reported)

    assert(loadstring(PortOptions.backAction))()
    assert(sent[table.getn(sent)] == "apply")
    assert(loadstring(PortOptions.items.Restart.action))()
    assert(sent[table.getn(sent) - 1] == "apply")
    assert(sent[table.getn(sent)] == "restart")
    io.open = open

    Cfg:Load()
    assert(loads == 2 and Cfg.Language == textLanguage)
    return checked
end

for _, case in ipairs(cases) do
    local checked = start(case[1], true, case)
    assert(table.getn(checked) == 1 and checked[1] == case[2])
end
local checked = start("cs", false, cases[1])
assert(table.getn(checked) == 1 and checked[1] == "Czech")
assert(table.getn(start("xx", true, cases[1])) == 0)
print("PASS launcher language, stale legacy choice, table fallback, translated Android labels and restart")

-- A mod owns its language; unrecognized and absent values use English port labels.
start("en", true, cases[1], "reload-custom-language")
start("en", true, cases[1], false)
