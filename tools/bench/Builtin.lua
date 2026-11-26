-- The original benchmark controller, measured from the beginning of its camera route.
function PKB.BuiltinStart()
    local p = Game._demoproc
    assert(p, "The original benchmark controller is missing")
    local delete = p.Delete
    function p:Delete()
        PKB.Send("bench/0")
        PKB.Send(string.format("builtin_done/frames%d/time%.3f", self._Frames, self._Time - self._StartTime))
        return delete(self)
    end
    p.Factor = 0
    p._Frames = 0
    p._StartTime = os.clock()
    p._Time = p._StartTime
    p._MinDelta = 10000
    p._MaxDelta = 0
    PKB.Send("bench/600/C5L1_Benchmark")
end
PKB.Send("builtin_ready")
