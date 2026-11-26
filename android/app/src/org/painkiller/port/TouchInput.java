package org.painkiller.port;

/**
 * Pointer ownership and sampling, independent of Android and the render rate (the UT3 port's
 * TouchInput). The native side turns the held bits into the game's own commands (Actions /
 * UIActions of Definitions.lua), the stick into the eight movement directions and the look
 * into mouse counts (android/host/pk_port.c).
 */
final class TouchInput {
    static final int FIRE = 1, ALT = 2, JUMP = 4, CARDS = 8, ZOOM = 16;
    static final int PREVIOUS = 32, NEXT = 64, PAUSE = 128, SCORES = 256;
    static final int WEAPON1 = 1 << 9, WEAPON14 = 1 << 22;
    static final int ROCKET_JUMP = 1 << 23, FORWARD_ROCKET_JUMP = 1 << 24, COMBO_FIRE = 1 << 25,
        BEST_WEAPON1 = 1 << 26, BEST_WEAPON2 = 1 << 27, SELECT_BEST1 = 1 << 28,
        SELECT_BEST2 = 1 << 29, QUICK_SAVE = 1 << 30, QUICK_LOAD = 1 << 31;
    static final int ALL = -1;
    /** What a contact does: drive the stick, turn the camera, or only hold its action. */
    static final int MOVEMENT = 1, LOOK = 2, BUTTON = 3, PASSIVE = 4;
    static final int DIR_FORWARD = 1, DIR_BACK = 2, DIR_LEFT = 4, DIR_RIGHT = 8;
    /** Buttons whose contact also turns the camera when dragged: a shooter needs the camera
     *  from the thumb that just fired or jumped, without lifting it first. */
    static final int LOOK_BUTTONS = FIRE | ALT | JUMP;
    /**
     * Look acceleration: a drag slower than ACCEL_SLOW dp/ms turns linearly; the
     * gain then rises evenly to ACCEL_MAX at ACCEL_FAST, so a quick swipe across
     * half the screen turns around while slow aiming keeps its precision.
     */
    static final float ACCEL_SLOW = .5f, ACCEL_FAST = 2.5f, ACCEL_MAX = 2.5f;
    /** Speed smoothing time constant; touch samples arrive every 4-8 ms. */
    static final float ACCEL_SMOOTH_MS = 30;
    interface Sink {
        void submit(float moveX, float moveY, float lookX, float lookY, int held);
        void reset();
    }
    private final Sink sink;
    private final int[] ids = new int[10], actions = new int[10], roles = new int[10], directions = new int[10];
    private final float[] x = new float[10], y = new float[10], speed = new float[10], untimed = new float[10];
    private final long[] times = new long[10];
    /** Every looking contact turns the camera by its own movement: a held button (a phone's
     *  shoulder trigger mapped onto Fire, a thumb resting on Jump) never blocks another finger. */
    private final boolean[] looks = new boolean[10];
    private int movement = -1;
    private int ammoPointer = -1, ammoCommand;
    private long ammoStartTime;
    private float ammoStartX, ammoStartY, ammoSlop, ammoDistance, ammoRightDistance;
    private int latched;
    private float anchorX, anchorY, moveX, moveY, analogX, analogY;
    private float radius = 60, gain = 2.2f, altGain = 1, density = 1;
    private boolean invertY, acceleration = true;

    TouchInput(Sink sink) { this.sink = sink; clear(); }

    void configure(float radiusPixels, float countsPerPixel, float alternativeGain, boolean invert) {
        radius = Math.max(1, finite(radiusPixels, 60));
        gain = Math.max(0.001f, finite(countsPerPixel, 2.2f));
        altGain = Math.max(0.1f, Math.min(3, finite(alternativeGain, 1)));
        invertY = invert;
    }
    void density(float value) { density = Math.max(.5f, Math.min(8, finite(value, 1))); }
    void acceleration(boolean enabled) { acceleration = enabled; }
    private boolean zoomed;
    void zoomed(boolean active) { zoomed = active; }

    private static float finite(float value, float fallback) {
        return Float.isNaN(value) || Float.isInfinite(value) ? fallback : value;
    }
    /** Camera gain at a smoothed finger speed in dp/ms (1 when slow). */
    static float accelerationGain(float dpPerMs) {
        float t = (dpPerMs - ACCEL_SLOW) / (ACCEL_FAST - ACCEL_SLOW);
        return 1 + (ACCEL_MAX - 1) * (Float.isFinite(t) ? Math.max(0, Math.min(1, t)) : 0);
    }

    private int find(int id) {
        for (int i = 0; i < ids.length; ++i) if (ids[i] == id) return i;
        return -1;
    }

    /** time: MotionEvent time in ms for look acceleration, -1 when unknown. */
    boolean down(int id, float px, float py, int action, int role, long time) {
        if (id < 0 || find(id) >= 0 || !valid(px, py) || (action & ~ALL) != 0) return false;
        int slot = find(-1);
        if (slot < 0) return false;
        // The stick zone holds one stick; a second finger there turns the camera, also on the left Fire.
        if (role == MOVEMENT && movement >= 0) role = LOOK;
        ids[slot] = id; actions[slot] = action; roles[slot] = role; x[slot] = px; y[slot] = py;
        times[slot] = time; speed[slot] = untimed[slot] = 0;
        if (role == MOVEMENT) {
            movement = slot; anchorX = px; anchorY = py; moveX = moveY = 0;
        }
        looks[slot] = role == LOOK || (role == BUTTON && Integer.bitCount(action) == 1 && (action & LOOK_BUTTONS) != 0);
        send(0, 0);
        return true;
    }

    /** The ammo panel starts as an ordinary look contact. A short horizontal flick can take it over. */
    void ammoDown(int id, float px, float py, long time, float screenWidth, float touchSlop) {
        if (!down(id, px, py, 0, LOOK, time) || !owns(id) || ammoPointer >= 0) return;
        ammoPointer = id;
        ammoCommand = 0;
        ammoStartX = px;
        ammoStartY = py;
        ammoStartTime = time;
        ammoSlop = touchSlop;
        ammoDistance = Math.max(2 * touchSlop, 32 * density);
        // A flick toward the right bezel can run out of screen before reaching the full distance.
        ammoRightDistance = Math.max(touchSlop, Math.min(ammoDistance, screenWidth - px - density));
    }

    private void trackAmmoFlick(int slot, float px, float py, long time) {
        float dx = px - ammoStartX, ax = Math.abs(dx), ay = Math.abs(py - ammoStartY);
        long elapsed = time - ammoStartTime;
        if (elapsed < 0 || elapsed > 200 || (ay > ammoSlop && ax <= 1.4f * ay)) {
            ammoPointer = -1;
        } else if (ax >= (dx > 0 ? ammoRightDistance : ammoDistance)) {
            if (ax > 1.4f * ay && ax >= .5f * density * elapsed) {
                ammoCommand = dx < 0 ? PREVIOUS : NEXT;
                looks[slot] = false;
            } else ammoPointer = -1;
        }
    }

    /** Call for every historical sample, then the current sample. */
    void move(int id, float px, float py, long time) {
        int slot = find(id);
        if (slot < 0 || !valid(px, py)) return;
        if (id == ammoPointer && ammoCommand == 0) trackAmmoFlick(slot, px, py, time);
        float dx = 0, dy = 0;
        if (slot == movement) {
            float nx = (px - anchorX) / radius, ny = (anchorY - py) / radius;
            float length = (float)Math.hypot(nx, ny);
            float magnitude = Math.max(0, Math.min(1, (length - 0.12f) / 0.88f));
            analogX = length > 0 ? nx / length * magnitude : 0;
            analogY = length > 0 ? ny / length * magnitude : 0;
            updateMovement();
        }
        if (looks[slot]) {
            float multiplier = (zoomed ? altGain : 1) * lookGain(slot, px - x[slot], py - y[slot], time);
            dx = (px - x[slot]) * gain * multiplier;
            dy = (py - y[slot]) * gain * multiplier * (invertY ? -1 : 1);
        }
        x[slot] = px; y[slot] = py;
        if (dx != 0 || dy != 0 || slot == movement) send(dx, dy);
    }

    /** Acceleration from the smoothed finger speed; untimed samples stay linear. */
    private float lookGain(int slot, float dx, float dy, long time) {
        if (!acceleration || time < 0) return 1;
        if (times[slot] < 0 || time < times[slot]) { times[slot] = time; untimed[slot] = speed[slot] = 0; return 1; }
        // Samples sharing a millisecond are timed together with the next one.
        untimed[slot] += (float)Math.hypot(dx, dy) / density;
        long dt = time - times[slot];
        if (dt > 0) {
            speed[slot] += (untimed[slot] / dt - speed[slot]) * (float)(1 - Math.exp(-dt / ACCEL_SMOOTH_MS));
            times[slot] = time; untimed[slot] = 0;
        }
        return accelerationGain(speed[slot]);
    }

    /** A movement contact around a fixed centre (the stick that does not float). */
    boolean fixed(int id, float px, float py, float cx, float cy, long time) {
        if (movement >= 0 || !down(id, px, py, 0, MOVEMENT, time)) return false;
        anchorX = cx; anchorY = cy;
        move(id, px, py, time);
        return true;
    }

    void up(int id, float px, float py, long time) {
        int slot = find(id);
        if (slot < 0) return;
        move(id, px, py, time);
        ids[slot] = -1; actions[slot] = roles[slot] = directions[slot] = 0; looks[slot] = false;
        if (movement == slot) { movement = -1; analogX = analogY = 0; }
        updateMovement();
        if (id == ammoPointer) {
            ammoPointer = -1;
            if (ammoCommand != 0) { pulse(ammoCommand); return; }
        }
        send(0, 0);
    }

    /** A one-tick command (next / previous weapon, pause): held for one packet, then released. */
    void pulse(int action) {
        int base = held();
        if ((base & action) != 0) return;
        sink.submit(moveX, moveY, 0, 0, base | action);
        send(0, 0);
    }

    void toggle(int action) { latched ^= action; send(0, 0); }
    boolean latched(int action) { return (latched & action) != 0; }

    int held() {
        int mask = latched;
        for (int i = 0; i < ids.length; ++i) if (ids[i] >= 0) mask |= actions[i];
        return mask;
    }
    boolean owns(int id) { return find(id) >= 0; }
    void action(int id, int action) {
        int slot = find(id);
        if (slot < 0 || (action & ~ALL) != 0) return;
        actions[slot] = action;
        send(0, 0);
    }
    void direction(int id, int mask) {
        int slot = find(id);
        if (slot < 0 || (mask & ~(DIR_FORWARD | DIR_BACK | DIR_LEFT | DIR_RIGHT)) != 0) return;
        directions[slot] = mask;
        updateMovement();
        send(0, 0);
    }
    boolean directionHeld(int mask) {
        for (int i = 0; i < ids.length; ++i) if (ids[i] >= 0 && (directions[i] & mask) != 0) return true;
        return false;
    }
    private void updateMovement() {
        int horizontal = 0, vertical = 0;
        for (int bits : directions) {
            if ((bits & DIR_LEFT) != 0) --horizontal;
            if ((bits & DIR_RIGHT) != 0) ++horizontal;
            if ((bits & DIR_FORWARD) != 0) ++vertical;
            if ((bits & DIR_BACK) != 0) --vertical;
        }
        float x = analogX + horizontal, y = analogY + vertical;
        float length = (float)Math.hypot(x, y), scale = length > 1 ? 1 / length : 1;
        moveX = x * scale; moveY = y * scale;
    }
    float anchorX() { return anchorX; }
    float anchorY() { return anchorY; }
    float moveX() { return moveX; }
    float moveY() { return moveY; }
    boolean moving() { return movement >= 0; }
    boolean hasContacts() {
        for (int id : ids) if (id >= 0) return true;
        return false;
    }
    private void send(float dx, float dy) { sink.submit(moveX, moveY, dx, dy, held()); }
    private static boolean valid(float x, float y) {
        return !Float.isNaN(x) && !Float.isNaN(y) && !Float.isInfinite(x) && !Float.isInfinite(y);
    }
    private void clear() {
        for (int i = 0; i < ids.length; ++i) { ids[i] = -1; actions[i] = roles[i] = directions[i] = 0; looks[i] = false; }
        ammoPointer = -1;
        movement = -1; moveX = moveY = analogX = analogY = 0; latched = 0;
    }
    void cancel() { clear(); sink.reset(); }
}
