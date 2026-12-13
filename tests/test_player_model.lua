-- The multiplayer player model keeps its 4:3 place and height in the frame.
dofile("tests/test_fps_rates.lua")
local w, h = 1024, 768
R3D = { ScreenSize = function() return w, h end }
local pos, look
CAM = {
	SetPos = function(x, y, z) pos = { x, y, z } end,
	LookAt = function(x, y, z) look = { x, y, z } end,
	UpdateViewport = function() end,
}
function PainMenu:RenderPlayerModel(name)
	CAM.SetPos(0, 5, 19)
	CAM.LookAt(-9.5, 1, 0)
	CAM.UpdateViewport()
	self.rendered = name
end
PortMenu:FitPlayerModel()

-- The engine's projection: 90 degrees across the width.
local function project(px, py, pz)
	local f = { look[1] - pos[1], look[2] - pos[2], look[3] - pos[3] }
	local n = math.sqrt(f[1] * f[1] + f[2] * f[2] + f[3] * f[3])
	for i = 1, 3 do f[i] = f[i] / n end
	local s = math.sqrt(f[1] * f[1] + f[3] * f[3])
	local rx, rz = -f[3] / s, f[1] / s
	local ux, uy, uz = -rz * f[2], rz * f[1] - rx * f[3], rx * f[2]
	local x, y, z = px - pos[1], py - pos[2], pz - pos[3]
	local depth = x * f[1] + y * f[2] + z * f[3]
	return 512 + 512 * (x * rx + z * rz) / depth,
		384 - 384 * (w / h) * (x * ux + y * uy + z * uz) / depth
end
local function close(a, b, e) return math.abs(a - b) < (e or 0.01) end

PainMenu:RenderPlayerModel("a")
assert(PainMenu.rendered == "a" and pos[1] == 0 and pos[2] == 5 and pos[3] == 19, "4:3 is unchanged")
local x0, y0 = project(0, 0, 0)
local _, top0 = project(0, 8, 0)
for _, size in { { 1616, 720 }, { 1808, 813 }, { 1440, 720 }, { 1280, 720 } } do
	w, h = size[1], size[2]
	PainMenu:RenderPlayerModel("b")
	local x, y = project(0, 0, 0)
	local _, top = project(0, 8, 0)
	assert(close(x, x0) and close(y, y0), "the feet stay on their place")
	assert(close(top, top0, 12), "the height stays within the frame")
end
w, h = 0, 0
PainMenu:RenderPlayerModel("c")
assert(pos[1] == 0 and pos[3] == 19, "a missing screen size changes nothing")
print("PASS player model keeps its frame")
