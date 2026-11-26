package org.painkiller.port;

/** Host regression for the shared ammo-panel, camera and back-edge touch region. */
public final class AmmoHudInputTest implements TouchInput.Sink {
    private final TouchInput input = new TouchInput(this);
    private float lookX, lookY;
    private int steps, lastStep, held;

    private AmmoHudInputTest() {
        input.acceleration(false);
        input.configure(60, 1, 1, false);
        input.density(1);
    }

    @Override public void submit(float mx, float my, float dx, float dy, int actions) {
        lookX += dx;
        lookY += dy;
        int step = actions & (TouchInput.PREVIOUS | TouchInput.NEXT);
        if (step != 0 && (held & step) == 0) { ++steps; lastStep = step; }
        held = actions;
    }
    @Override public void reset() { held = 0; }

    private static void check(boolean ok, String message) {
        if (!ok) throw new AssertionError(message);
    }

    private void down(float x) { input.ammoDown(3, x, 390, 1000, 800, 8); }

    private static int target(int control, boolean swipe, boolean edge, float x, float y) {
        return TouchLayout.pressTarget(control, swipe, edge, x, y, 800, 400, 1);
    }

    private static void edgeFlick(boolean right) {
        // At x=784 only 15 whole pixels remain in a view 800 pixels wide.
        check(target(-1, true, true, 784, 390) == TouchLayout.AMMO_HUD, "ammo wins the overlapping Back strip");
        AmmoHudInputTest t = new AmmoHudInputTest();
        t.down(784);
        int sign = right ? 1 : -1;
        t.input.move(3, 784 + 4 * sign, 390, 1005);
        check(t.lookX == 4 * sign && t.steps == 0, "look starts before flick commitment");
        t.input.move(3, right ? 799 : 741, 390, 1020);
        check(t.lookX == 4 * sign && t.steps == 0, "flick takes over look and waits for release");
        t.input.up(3, right ? 799 : 720, 390, 1050);
        check(t.steps == 1 && t.lastStep == (right ? TouchInput.NEXT : TouchInput.PREVIOUS), "one step on lift");
        check(t.lookX == 4 * sign && !t.input.hasContacts(), "no residual look after release");
    }

    private static void normalLook() {
        AmmoHudInputTest t = new AmmoHudInputTest();
        t.down(740);
        t.input.up(3, 740, 390, 1030);
        check(t.lookX == 0 && t.lookY == 0 && t.steps == 0, "tap produces no camera or weapon action");
        t.down(740);
        t.input.up(3, 700, 355, 1030);
        check(t.lookX == -40 && t.lookY == -35 && t.steps == 0, "a fast diagonal drag stays look");
        t = new AmmoHudInputTest();
        t.down(740);
        t.input.move(3, 740, 350, 1020);
        t.input.up(3, 690, 345, 1060);
        check(t.lookX == -50 && t.lookY == -45 && t.steps == 0, "vertical drag remains look when it curves");
        t = new AmmoHudInputTest();
        t.down(740);
        t.input.move(3, 726, 390, 1040);
        t.input.move(3, 708, 390, 1140);
        t.input.up(3, 640, 390, 1180);
        check(t.lookX == -100 && t.steps == 0, "slow horizontal pan remains look");
        t = new AmmoHudInputTest();
        t.down(740);
        t.input.up(3, 758, 388, 1040);
        check(t.lookX == 18 && t.lookY == -2 && t.steps == 0, "short drag includes the final sample");
    }

    private static void cancelAndOtherFinger() {
        AmmoHudInputTest t = new AmmoHudInputTest();
        t.input.down(2, 100, 100, TouchInput.FIRE, TouchInput.BUTTON, 995);
        t.down(740);
        t.input.move(3, 690, 390, 1030);
        t.input.move(2, 100, 111, 1040);
        t.input.up(2, 100, 114, 1050);
        check(t.steps == 0 && t.lookY == 14 && t.held == 0, "other pointer moves and releases independently");
        t.input.cancel();
        t.input.up(3, 690, 390, 1060);
        check(t.steps == 0 && !t.input.hasContacts(), "cancel drops a committed flick");
        t.down(740);
        t.input.up(3, 700, 390, 1040);
        check(t.steps == 1 && t.lastStep == TouchInput.PREVIOUS, "up-only flick works after pointer id reuse");
    }

    public static void main(String[] args) {
        edgeFlick(false);
        edgeFlick(true);
        check(target(-1, false, true, 784, 390) == TouchLayout.BACK_EDGE, "disabled ammo swipe preserves Back");
        check(target(-1, true, true, 784, 320) == TouchLayout.BACK_EDGE, "Back outside ammo panel");
        check(target(TouchLayout.FIRE, true, true, 784, 390) == TouchLayout.FIRE, "placed button wins both regions");
        normalLook();
        cancelAndOtherFinger();
        System.out.println("AmmoHudInputTest passed");
    }
}
