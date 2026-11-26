package org.painkiller.port;

/** Host regression for commands produced by a real gesture and overlapping fire contacts. */
public final class WeaponControlsTest {
    private static final int OWNED = 0x7f, CURRENT = 2 << 8, LAST = 5 << 16;
    private static final int STATE = OWNED | CURRENT | LAST;
    private static final int LAST_ACTION = TouchInput.WEAPON1 << 4;

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static WeaponGesture down() {
        WeaponGesture g = new WeaponGesture();
        check(g.begin(3, 200, 150, 8, 1, 1000), "claim weapon contact");
        check(!g.begin(9, 100, 100, 8, 1, 1000), "second thumb cannot steal capture");
        return g;
    }

    private static void tapsAndSwipes() {
        check(down().finish(202, 150, STATE, true, WeaponGesture.TAP_LAST, 1050) == LAST_ACTION, "last equipped");
        check(down().finish(200, 150, OWNED | CURRENT, true, WeaponGesture.TAP_LAST, 1050) == TouchInput.NEXT, "no history");
        check(down().finish(200, 150, STATE & ~(1 << 4), true, WeaponGesture.TAP_LAST, 1050) == TouchInput.NEXT, "lost last slot");
        check(down().finish(200, 150, STATE, true, WeaponGesture.TAP_NEXT, 1050) == TouchInput.NEXT, "tap next");
        check(down().finish(200, 150, STATE, true, WeaponGesture.TAP_OFF, 1050) == 0, "tap disabled");
        WeaponGesture slow = down();
        check(slow.finish(200, 150, STATE, true, WeaponGesture.TAP_LAST, 1400) == LAST_ACTION,
            "slow tap uses configured action when the wheel never opened");
        WeaponGesture unavailable = down();
        check(!unavailable.openWheel(0, 0, 0, 0, 1), "wheel cannot open with empty bounds");
        check(unavailable.finish(200, 150, STATE, false, WeaponGesture.TAP_NEXT, 1050) == TouchInput.NEXT,
            "failed wheel opening preserves tap");
        WeaponGesture preview = down();
        check(preview.openWheel(0, 0, 400, 300, 1) && preview.wheel, "wheel visible immediately on press");
        check(preview.finish(200, 150, STATE, true, WeaponGesture.TAP_LAST, 1050) == LAST_ACTION,
            "quick tap on immediate preview keeps configured action");
        WeaponGesture opened = down();
        check(opened.openWheel(0, 0, 400, 300, 1), "wheel opened before release");
        check(opened.finish(200, 150, STATE, true, WeaponGesture.TAP_LAST, 1400) == 0,
            "stationary open wheel release cancels");
        check(down().finish(224, 150, STATE, true, WeaponGesture.TAP_LAST, 1050) == TouchInput.NEXT, "swipe right");
        check(down().finish(168, 150, STATE, true, WeaponGesture.TAP_LAST, 1050) == TouchInput.PREVIOUS, "swipe left");
        check(down().finish(224, 190, STATE, true, WeaponGesture.TAP_LAST, 1050) == 0, "diagonal drag");
        check(down().finish(240, 150, STATE, false, WeaponGesture.TAP_LAST, 1050) == 0, "swipe disabled");
        WeaponGesture g = down();
        g.move(130, 150, STATE);
        g.move(200, 150, STATE);
        check(!g.openWheel(0, 0, 400, 300, 1), "dragging back does not arm wheel");
        check(g.finish(200, 150, STATE, true, WeaponGesture.TAP_LAST, 1050) == 0, "dragging back does not tap");
    }

    private static void wheel() {
        for (int slot = 0; slot < WeaponGesture.SLOT_COUNT; ++slot) {
            WeaponGesture g = down();
            check(g.openWheel(0, 0, 400, 300, 1), "open wheel");
            double angle = Math.toRadians(WeaponGesture.sectorStart(slot) + 180.0 / WeaponGesture.SLOT_COUNT);
            float x = g.centerX + (float)Math.cos(angle) * g.radius * .69f;
            float y = g.centerY + (float)Math.sin(angle) * g.radius * .69f;
            g.move(x, y, STATE);
            check(g.selected == slot, "drawn label matches hit sector " + slot);
            g.updateSelection(STATE & ~(1 << slot));
            check(g.selected == -1, "lost slot cannot stay selected");
            check(g.finish(x, y, STATE, true, WeaponGesture.TAP_LAST, 1050) == (TouchInput.WEAPON1 << slot), "release commits slot");
            check(g.finish(x, y, STATE, true, WeaponGesture.TAP_LAST, 1050) == 0, "single commit");
        }
        WeaponGesture g = down();
        g.openWheel(0, 0, 400, 300, 1);
        g.move(300, 150, STATE);
        check(g.finish(g.centerX, g.centerY, STATE, true, WeaponGesture.TAP_LAST, 1050) == 0, "center cancels");
        g = down();
        g.openWheel(0, 0, 400, 300, 1);
        g.move(300, 150, STATE);
        g.cancel();
        check(g.finish(300, 150, STATE, true, WeaponGesture.TAP_LAST, 1050) == 0, "system cancel never commits");
        g = edgeWheel();
        check(g.centerX - g.radius >= 10 && g.centerY - g.radius >= 4 && g.centerY + g.radius <= 118, "wheel fits inset");
        check(g.finish(14, 8, STATE, true, WeaponGesture.TAP_LAST, 1400) == 0, "stationary hold at screen edge cancels");
        g = edgeWheel();
        g.move(23, 8, STATE);
        check(g.selected == -1, "drift just over touch slop must not highlight an edge sector");
        check(g.finish(26, 8, STATE, true, WeaponGesture.TAP_LAST, 1050) == 0, "small drift cancels at screen edge");
        g = edgeWheel();
        float x = 14 + g.deadZone() + 1;
        g.move(x, 8, STATE);
        int slot = TouchLayout.weaponSector(x - g.centerX, 8 - g.centerY, STATE);
        check(slot >= 0 && g.selected == slot, "drag from original press arms edge wheel");
        slot = TouchLayout.weaponSector(14 - g.centerX, 8 - g.centerY, STATE);
        check(g.finish(14, 8, STATE, true, WeaponGesture.TAP_LAST, 1050) == (TouchInput.WEAPON1 << slot),
            "after arming, select by the displayed wheel center");
    }

    private static WeaponGesture edgeWheel() {
        WeaponGesture g = new WeaponGesture();
        check(g.begin(4, 14, 8, 8, 1, 1000), "claim edge press");
        check(g.openWheel(10, 4, 190, 118, 1), "open clamped wheel");
        return g;
    }

    private static final class Sink implements TouchInput.Sink {
        int previous, presses, releases;
        int action;
        @Override public void submit(float x, float y, float dx, float dy, int held) {
            if (((held ^ previous) & action) != 0) {
                if ((held & action) == 0) ++releases;
                else ++presses;
            }
            previous = held;
        }
        @Override public void reset() { previous = 0; }
    }

    private static void duplicateFire(int action) {
        Sink sink = new Sink();
        sink.action = action;
        TouchInput input = new TouchInput(sink);
        input.down(0, 10, 20, action, TouchInput.MOVEMENT, 0);
        input.down(1, 240, 20, action, TouchInput.BUTTON, 10);
        input.pulse(TouchInput.NEXT);
        input.up(0, 10, 20, 40);
        check((input.held() & action) != 0, "other thumb keeps firing");
        input.up(1, 240, 20, 60);
        check(input.held() == 0 && sink.presses == 1 && sink.releases == 1, "one shared fire hold");
    }

    private static void arrowPlacement() {
        int previous = TouchLayout.PREVIOUS_WEAPON, next = TouchLayout.NEXT_WEAPON;
        float[] customX = new float[TouchLayout.COUNT];
        java.util.Arrays.fill(customX, Float.NaN);
        for (int control : new int[]{previous, next}) {
            customX[control] = .5f;
            check(TouchLayout.canShiftCluster(customX), "placed arrow leaves the shared HUD shift enabled");
        }
        for (int control = TouchLayout.FIRE; control <= TouchLayout.WEAPON; ++control) {
            customX[control] = .5f;
            check(!TouchLayout.canShiftCluster(customX), "manual combat placement disables the shared shift");
            customX[control] = Float.NaN;
        }
        check(!TouchLayout.mirrorsCustomX(previous) && !TouchLayout.mirrorsCustomX(next),
            "saved arrow coordinates keep their screen positions for either hand");
        check(TouchLayout.mirrorsCustomX(TouchLayout.FIRE2) && TouchLayout.mirrorsCustomX(TouchLayout.ALT2),
            "custom fire buttons follow their firing hand");
        for (boolean leftHanded : new boolean[]{false, true}) {
            float prevX = TouchLayout.anchor(previous, 0, 0, 800, 360, 1, 1, leftHanded)[0];
            float nextX = TouchLayout.anchor(next, 0, 0, 800, 360, 1, 1, leftHanded)[0];
            check(prevX < nextX, "default Previous is left of Next");
            check(leftHanded ? nextX < 400 : prevX > 400, "default arrows follow the combat thumb");
        }
    }

    public static void main(String[] args) {
        tapsAndSwipes();
        wheel();
        duplicateFire(TouchInput.FIRE);
        duplicateFire(TouchInput.ALT);
        arrowPlacement();
        for (int c : new int[]{TouchLayout.PREVIOUS_WEAPON, TouchLayout.NEXT_WEAPON, TouchLayout.ALT2})
            check(!TouchLayout.hiddenByDefault(c), "requested controls visible by default");
        check(TouchLayout.hitDistance(799, 64, 760, 100, 40, 800, 400, 4) <= 40, "right edge has no dead strip");
        check(TouchLayout.hitDistance(1, 64, 40, 100, 40, 800, 400, 4) <= 40, "left cutout strip accepts buttons");
        check(TouchLayout.hitDistance(799, 64, 700, 100, 40, 800, 400, 4) > 40, "inset button does not claim edge");
        check(TouchLayout.hitDistance(799, 20, 760, 100, 40, 800, 400, 4) > 40, "edge target remains bounded vertically");
        System.out.println("WeaponControlsTest passed");
    }
}
