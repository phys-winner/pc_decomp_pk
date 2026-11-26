package org.painkiller.port;

/** A single captured contact on the weapon button. Only release commits a command. */
final class WeaponGesture {
    static final long HOLD_MS = 360;
    static final int TAP_OFF = 0, TAP_LAST = 1, TAP_NEXT = 2;
    static final int SLOT_COUNT = 7;
    int pointer = -1, selected = -1;
    boolean wheel;
    float centerX, centerY, radius;
    private float startX, startY;
    private float fingerX, fingerY, slop, swipeDistance;
    private boolean dragged, wheelArmed;
    private long downTime;

    boolean begin(int id, float x, float y, float touchSlop, float density, long time) {
        if (pointer >= 0) return false;
        pointer = id;
        startX = fingerX = x;
        startY = fingerY = y;
        slop = touchSlop;
        swipeDistance = Math.max(touchSlop * 2, 24 * density);
        downTime = time;
        return true;
    }

    boolean openWheel(float left, float top, float right, float bottom, float density) {
        if (pointer < 0 || dragged) return false;
        radius = Math.min(116 * density, Math.min(right - left, bottom - top) * .48f);
        if (radius <= 0) return false;
        centerX = Math.max(left + radius, Math.min(right - radius, startX));
        centerY = Math.max(top + radius, Math.min(bottom - radius, startY));
        wheel = true;
        return true;
    }

    void move(float x, float y, int state) {
        fingerX = x;
        fingerY = y;
        double travel = Math.hypot(x - startX, y - startY);
        if (travel > slop) dragged = true;
        // Clamping the wheel to the screen can put the original press inside a sector.
        if (wheel && dragged && travel >= deadZone()) wheelArmed = true;
        updateSelection(state);
    }

    void updateSelection(int state) {
        if (!wheel) return;
        float dx = fingerX - centerX, dy = fingerY - centerY;
        selected = wheelArmed && Math.hypot(dx, dy) >= deadZone() ? TouchLayout.weaponSector(dx, dy, state) : -1;
    }

    float deadZone() { return radius * .32f; }

    static float sectorStart(int slot) { return -180f + slot * 360f / SLOT_COUNT; }

    static int tapAction(int tap, int state) {
        if (tap == TAP_NEXT) return TouchInput.NEXT;
        if (tap != TAP_LAST) return 0;
        int last = (state >>> 16) & 7, current = (state >>> 8) & 7;
        if (last != 0 && last != current && (state & (1 << (last - 1))) != 0)
            return TouchInput.WEAPON1 << (last - 1);
        return TouchInput.NEXT;
    }

    int finish(float x, float y, int state, boolean allowSwipe, int tap, long time) {
        if (pointer < 0) return 0;
        move(x, y, state);
        float dx = x - startX, dy = y - startY;
        int action = 0;
        if (wheel) {
            if (selected >= 0) action = TouchInput.WEAPON1 << selected;
            else if (!dragged && time - downTime < HOLD_MS) action = tapAction(tap, state);
        } else if (allowSwipe && Math.abs(dx) >= swipeDistance && Math.abs(dx) > 1.4f * Math.abs(dy)) {
            action = dx < 0 ? TouchInput.PREVIOUS : TouchInput.NEXT;
        } else if (!dragged) action = tapAction(tap, state);
        cancel();
        return action;
    }

    void cancel() {
        pointer = selected = -1;
        wheel = dragged = wheelArmed = false;
    }
}
