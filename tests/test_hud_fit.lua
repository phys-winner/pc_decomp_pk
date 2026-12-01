-- Exercise the real DrawQuadRGBA wrapper on the game's Lua 5.0 interpreter.
dofile("tests/test_fps_rates.lua")
local w, h = 2400, 1080
R3D = { ScreenSize = function() return w, h end }
local drawn
HUD = { DrawQuadRGBA = function(...) drawn = arg end }
local quad = PortMenu.HudFit.HUD.DrawQuadRGBA
local u, s = w / 1024, h / 768
local function close(a, b) return math.abs(a - b) < 0.02 end
local function draw(texture, x, y, width, height)
	quad(texture, x, y, width, height, 100, 100, 100, 255)
	assert(drawn and drawn.n == 9)
end

draw(nil, w / 2 - 50, h - 17, 100, 13)
assert(close(drawn[2], w / 2 - 50) and close(drawn[4], 100), "speedmeter keeps pixel dimensions")
draw(nil, w / 2 - 50, h - 17, 600, 13)
assert(close(drawn[4], 600), "long speed fill keeps pixel width")
draw(nil, 300 * u, h / 2 - 5 * s, 440 * u, 1)
assert(close(drawn[2], 300 * u) and close(drawn[4], 440 * u), "stats separator stays with its text")
draw("icon", 100 * u, h - 17, 64 * u, 13)
assert(close(drawn[4], 64 * s), "small textured icon remains fitted")
draw(nil, 100 * u, h - 17, 64 * u, 13)
assert(close(drawn[4], 64 * s), "unrelated small bar remains fitted")
draw(nil, 0, 0, w, h)
assert(close(drawn[4], w), "full-screen overlay stays full-screen")
draw("panel", 29 * u, 0, 966 * u, 180 * s)
assert(close(drawn[4], 966 * s), "150% Interface with 140% advanced HUD still fits the top panel")
w, h = 1024, 768
draw("icon", 100, 700, 64, 13)
assert(close(drawn[2], 100) and close(drawn[4], 64), "4:3 remains unchanged")
w, h = 0, 0
draw("icon", 100, 10, 64, 13)
assert(close(drawn[2], 100) and close(drawn[4], 64), "missing viewport leaves geometry unchanged")
print("PASS real HUD wrapper and exact raw-pixel exceptions")

w, h = 2400, 1080
local digits = {}
HUD.DrawQuad = function(texture, x, y, width, height)
	table.insert(digits, {x, width})
end
Hud = {
	Render = function() end,
	DrawDigitsText = function(self, x, y, text, scale, warning)
		for i = 0, 4 do HUD.DrawQuad("digit", x + i * 33.6 * u, y, 38.4 * u, 48 * s) end
		if warning == "error" then error("digit draw failed") end
	end,
}
PortMenu:FitHud()
for i, xy in {{209*u,21*s}, {730*u,650*s}, {78*u,650*s}} do
	digits = {}
	Hud:DrawDigitsText(xy[1], xy[2], "00016", 1.2)
	for j = 2, table.getn(digits) do
		assert(close(digits[j][1] - digits[j-1][1], 33.6*s), "scaled counter stays together across zone boundaries")
	end
	assert(PortMenu.HudFit.zone == nil, "counter anchor is scoped")
end
local ok = pcall(Hud.DrawDigitsText, Hud, 209*u,21*s,"00016",1.2,"error")
assert(not ok and PortMenu.HudFit.zone == nil, "failed digit draw restores the anchor")
print("PASS enlarged top/left/right counters share one anchor and restore it on errors")
