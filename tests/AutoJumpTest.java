package org.painkiller.port;

public final class AutoJumpTest {
    static final class Native implements AutoJump.Sink {
        boolean active;
        int singles;
        public boolean update(int mode, int command) {
            if (command >= 0) active = mode != 0 && command == 1;
            if (command == 2) ++singles;
            return active;
        }
    }
    private static void check(boolean value) { if (!value) throw new AssertionError(); }
    public static void main(String[] args) {
        Native nativeState = new Native();
        AutoJump jump = new AutoJump(nativeState);
        check(jump.filter(TouchInput.JUMP, 0) == TouchInput.JUMP);
        jump.filter(0, 1000);
        jump.mode(1);
        check(jump.filter(TouchInput.JUMP, 1100) == TouchInput.JUMP);
        jump.filter(0, 1150);
        check(jump.filter(TouchInput.JUMP, 1400) == 0 && nativeState.active);
        jump.filter(0, 1450);
        check(jump.filter(TouchInput.JUMP, 2000) == 0 && !nativeState.active);
        check(nativeState.singles == 1);
        jump.filter(0, 2050);
        check(jump.filter(TouchInput.JUMP, 2100) == TouchInput.JUMP && !nativeState.active);
        jump.filter(0, 2400); // Long first press must not arm a double tap.
        jump.filter(TouchInput.JUMP, 2450);
        check(!nativeState.active);
        jump.reset();
        jump.mode(2);
        check(jump.filter(TouchInput.JUMP | TouchInput.FIRE, 3000) == TouchInput.FIRE);
        check(nativeState.active);
        jump.filter(0, 6000);
        check(!nativeState.active);
        jump.filter(TouchInput.JUMP, 7000);
        jump.mode(0);
        check(!nativeState.active);
        System.out.println("PASS autojump gestures: off, double tap window, disable exactly once, long press, hold and reset");
    }
}
