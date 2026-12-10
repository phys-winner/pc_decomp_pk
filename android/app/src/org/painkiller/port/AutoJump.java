package org.painkiller.port;

/** Touch-only gesture state; the native input tick owns repeat timing. */
final class AutoJump {
    interface Sink { boolean update(int mode, int command); }
    private final Sink sink;
    private int mode;
    private boolean down, active, suppress, candidate;
    private long pressed, released;

    AutoJump(Sink sink) { this.sink = sink; }
    void mode(int value) {
        value = Math.max(0, Math.min(2, value));
        if (mode == value) return;
        reset();
        mode = value;
        sink.update(mode, 0);
    }
    void reset() {
        down = active = suppress = candidate = false;
        sink.update(mode, 0);
    }
    int filter(int held, long time) {
        boolean jump = (held & TouchInput.JUMP) != 0;
        if (jump != down) {
            if (jump) {
                pressed = time;
                if (mode == 2) active = sink.update(mode, 1);
                else if (mode == 1) {
                    // Query native state too: a death can reset it between UI packets.
                    active = sink.update(mode, -1);
                    if (active) {
                        active = sink.update(mode, 2);
                        suppress = true;
                        candidate = false;
                    } else if (candidate && time - released <= 300) {
                        active = sink.update(mode, 1);
                        candidate = false;
                    } else candidate = false;
                }
            } else {
                if (mode == 2) active = sink.update(mode, 0);
                candidate = mode == 1 && !active && !suppress && time - pressed <= 250;
                released = time;
                suppress = false;
            }
            down = jump;
        }
        return mode == 2 || active || suppress ? held & ~TouchInput.JUMP : held;
    }
}
