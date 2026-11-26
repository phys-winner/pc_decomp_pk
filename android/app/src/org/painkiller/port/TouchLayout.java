package org.painkiller.port;

import java.util.List;

/** Deterministic control placement (the UT3 port's TouchLayout), independent of Android for host checks. */
final class TouchLayout {
    private TouchLayout() {}
    /** Stable control ids; saved custom positions use NAMES, never these numbers. */
    static final int FIRE = 0, ALT = 1, JUMP = 2, ZOOM = 3, CARDS = 4, WEAPON = 5, PAUSE = 6, SCORES = 7,
        FIRE2 = 8, STICK = 9, WEAPON1 = 10, WEAPON2 = 11, WEAPON3 = 12, WEAPON4 = 13, WEAPON5 = 14,
        WEAPON6 = 15, WEAPON7 = 16, WEAPON8 = 17, WEAPON9 = 18, WEAPON10 = 19, WEAPON11 = 20,
        WEAPON12 = 21, WEAPON13 = 22, WEAPON14 = 23, ROCKET_JUMP = 24,
        FORWARD_ROCKET_JUMP = 25, COMBO_FIRE = 26, BEST_WEAPON1 = 27, BEST_WEAPON2 = 28,
        SELECT_BEST1 = 29, SELECT_BEST2 = 30, QUICK_SAVE = 31, QUICK_LOAD = 32, UI_PAUSE = 33,
        SCREENSHOT = 34, SAY_ALL = 35, SAY_TEAM = 36, FLASHLIGHT = 37,
        MOVE_FORWARD = 38, MOVE_BACK = 39, MOVE_LEFT = 40, MOVE_RIGHT = 41,
        PREVIOUS_WEAPON = 42, NEXT_WEAPON = 43, ALT2 = 44, COUNT = 45;
    static final String[] NAMES = {"fire", "alt", "jump", "zoom", "cards", "weapon", "pause", "scores", "fire2", "stick",
        "weapon1", "weapon2", "weapon3", "weapon4", "weapon5", "weapon6", "weapon7", "weapon8", "weapon9", "weapon10",
        "weapon11", "weapon12", "weapon13", "weapon14", "rocketJump", "forwardRocketJump", "comboFire", "bestWeapon1",
        "bestWeapon2", "selectBest1", "selectBest2", "quickSave", "quickLoad", "uiPause", "screenshot",
        "sayAll", "sayTeam", "flashlight", "moveForward", "moveBack", "moveLeft", "moveRight",
        "previousWeapon", "nextWeapon", "alt2"};
    /** Anchor corners of the safe area. */
    static final int BOTTOM_RIGHT = 0, BOTTOM_LEFT = 1, TOP_LEFT = 2, TOP_RIGHT = 3;
    /** The game prints its messages in the top-left corner: the utilities take the top right. */
    static final int[] CORNER = new int[COUNT];
    static {
        java.util.Arrays.fill(CORNER, BOTTOM_RIGHT);
        CORNER[PAUSE] = TOP_LEFT; CORNER[SCORES] = TOP_RIGHT;
        CORNER[FIRE2] = CORNER[ALT2] = CORNER[STICK] = BOTTOM_LEFT;
        CORNER[MOVE_FORWARD] = CORNER[MOVE_BACK] = CORNER[MOVE_LEFT] = CORNER[MOVE_RIGHT] = BOTTOM_LEFT;
    }
    /**
     * Centres in dp from the anchor corner, and diameters. The right thumb's arc
     * holds the combat cluster: Fire in its middle, Jump below it, secondary fire
     * and zoom at the edge, weapon and the golden cards inward. The mirrored
     * pair of fire buttons sits above the movement stick.
     */
    static final float[] DX = new float[COUNT], DY = new float[COUNT], SIZE = new float[COUNT];
    static {
        float fireSize = 80;
        float[] x = {140, 48, 140, 48, 230, 230, 30, 82, 150, 132};
        float[] y = {142, 156, 50, 80, 218, 128, 30, 30, 220, 112};
        float[] s = {fireSize, fireSize, 70, 62, 62, 68, 44, 44, fireSize, 120};
        System.arraycopy(x, 0, DX, 0, x.length); System.arraycopy(y, 0, DY, 0, y.length); System.arraycopy(s, 0, SIZE, 0, s.length);
        for (int i = 10; i < 38; ++i) { DX[i] = 32 + (i % 4) * 52; DY[i] = 36 + (i / 4) * 48; SIZE[i] = 48; }
        DX[MOVE_FORWARD] = 76; DY[MOVE_FORWARD] = 205; SIZE[MOVE_FORWARD] = 52;
        DX[MOVE_BACK] = 76; DY[MOVE_BACK] = 305; SIZE[MOVE_BACK] = 52;
        DX[MOVE_LEFT] = 26; DY[MOVE_LEFT] = 255; SIZE[MOVE_LEFT] = 52;
        DX[MOVE_RIGHT] = 126; DY[MOVE_RIGHT] = 255; SIZE[MOVE_RIGHT] = 52;
        DX[ALT2] = 58; DY[ALT2] = DY[FIRE2]; SIZE[ALT2] = fireSize;
        DX[PREVIOUS_WEAPON] = 280; DY[PREVIOUS_WEAPON] = 54; SIZE[PREVIOUS_WEAPON] = 48;
        DX[NEXT_WEAPON] = 208; DY[NEXT_WEAPON] = 54; SIZE[NEXT_WEAPON] = 48;
    }
    /** Smallest finger target, whatever the player's control size. */
    static final float MIN_DP = 44;
    /** Baseline for spacing the thumb arc when its smaller controls reach the target floor. */
    static final float SMALLEST_DP = 62;
    /** Combat controls follow the thumbs in left-handed mode; utilities keep their corner. */
    static boolean mirrored(int control) {
        return clustered(control) || control == FIRE2 || control == ALT2 || control == STICK;
    }
    /** Saved arrow positions have always used screen coordinates, in both handedness modes. */
    static boolean mirrorsCustomX(int control) {
        return mirrored(control) && control != PREVIOUS_WEAPON && control != NEXT_WEAPON;
    }
    /** Order of placement: what the thumb uses most claims its place first. */
    static final int[] ORDER = {FIRE, JUMP, ALT, ZOOM, WEAPON, CARDS, FIRE2, ALT2, PAUSE, SCORES, STICK,
        PREVIOUS_WEAPON, NEXT_WEAPON,
        WEAPON1, WEAPON2, WEAPON3, WEAPON4, WEAPON5, WEAPON6, WEAPON7, WEAPON8, WEAPON9, WEAPON10,
        WEAPON11, WEAPON12, WEAPON13, WEAPON14, ROCKET_JUMP, FORWARD_ROCKET_JUMP, COMBO_FIRE, BEST_WEAPON1,
        BEST_WEAPON2, SELECT_BEST1, SELECT_BEST2, QUICK_SAVE, QUICK_LOAD, UI_PAUSE, SCREENSHOT, SAY_ALL, SAY_TEAM, FLASHLIGHT,
        MOVE_FORWARD, MOVE_BACK, MOVE_LEFT, MOVE_RIGHT};
    /** Height of the default controls in dp, including the fire pair above the stick. */
    static final float CLUSTER_DP = 266;
    private static final float TOP_HUD_HEIGHT = .16f;

    /** Largest control scale at which the right cluster still fits a short screen. */
    static float fitScale(float scale, float safeHeightDp) {
        float limit = Math.max(.65f, (safeHeightDp * (1 - TOP_HUD_HEIGHT) - 4) / CLUSTER_DP);
        return Math.max(.65f, Math.min(Float.isFinite(scale) ? scale : 1, limit));
    }

    /** Default centre {x,y} in pixels for a control inside the safe rectangle. */
    static float[] anchor(int control, float left, float top, float right, float bottom, float density,
                          float scale, boolean leftHanded) {
        int corner = CORNER[control];
        if (leftHanded && mirrored(control))
            corner = corner == BOTTOM_RIGHT ? BOTTOM_LEFT : corner == BOTTOM_LEFT ? BOTTOM_RIGHT :
                corner == TOP_LEFT ? TOP_RIGHT : TOP_LEFT;
        // Below the smallest designed control the 44dp floor keeps sizes, so spacing stops shrinking too.
        float spacing = mirrored(control) ? Math.max(scale, MIN_DP / SMALLEST_DP) : 1;
        int column = control;
        // The pair follows the combat thumb, with Previous to the left of Next on either hand.
        if (leftHanded && control == PREVIOUS_WEAPON) column = NEXT_WEAPON;
        if (leftHanded && control == NEXT_WEAPON) column = PREVIOUS_WEAPON;
        float dx = DX[column] * density * spacing;
        float dy = DY[control] * density * spacing;
        float x = corner == BOTTOM_RIGHT || corner == TOP_RIGHT ? right - dx : left + dx;
        float y = corner == BOTTOM_RIGHT || corner == BOTTOM_LEFT ? bottom - dy : top + dy;
        return new float[]{x, y};
    }
    static float size(int control, float density, float scale) {
        return Math.max(MIN_DP, SIZE[control] * (mirrored(control) ? scale : 1)) * density;
    }

    static int weaponSector(float dx, float dy, int available) {
        double sweep = (Math.atan2(dy, dx) + Math.PI) / (Math.PI * 2);
        int slot = (int)(sweep * 7) % 7;
        return (available & (1 << slot)) != 0 ? slot : -1;
    }

    /**
     * The original HUD in this rectangle (the full game surface), measured on a
     * 2424x1080 Pixel 10a at the game's HUD size 1: the health and armour panel
     * bottom left, the ammunition panel bottom right, the compass with the soul and
     * gold counters at the top centre. Default controls keep clear of them; a
     * player's own placement is never moved.
     */
    static void reserveHud(float left, float top, float right, float bottom, List<float[]> out) {
        float w = right - left, h = bottom - top;
        if (!(w > 0) || !(h > 0)) return;
        out.add(new float[]{left, bottom - .125f * h, left + .28f * h, bottom});
        out.add(new float[]{right - .28f * h, bottom - .125f * h, right, bottom});
        out.add(new float[]{left + w * .5f - .49f * h, top, left + w * .5f + .49f * h, top + TOP_HUD_HEIGHT * h});
    }

    static final int AMMO_HUD = -2, BACK_EDGE = -3;

    /** A placed control wins over the scaled ammo panel, which in turn wins over the Back strip. */
    static int pressTarget(int control, boolean ammoEnabled, boolean backEdge, float x, float y,
                           float width, float height, float hudScale) {
        if (control >= 0) return control;
        float h = height * hudScale;
        if (ammoEnabled && x >= width - .28f * h && y >= height - .125f * h) return AMMO_HUD;
        return backEdge ? BACK_EDGE : -1;
    }

    static boolean overlaps(float[] a, float[] b, float gap) {
        return a[0] < b[2] + gap && a[2] + gap > b[0] && a[1] < b[3] + gap && a[3] + gap > b[1];
    }
    private static boolean fits(float[] r, List<float[]> others, float gap) {
        if (others != null) for (float[] other : others) if (overlaps(r, other, gap)) return false;
        return true;
    }

    /**
     * Square {left,top,right,bottom} of the given size nearest to (cx,cy) inside
     * the area which overlaps neither occupied nor reserved rectangles; null
     * without room.
     */
    static float[] place(float cx, float cy, float size, float left, float top, float right, float bottom,
                         float step, float gap, List<float[]> occupied, List<float[]> reserved) {
        if (!(size > 0) || !(step > 0) || right - left < size || bottom - top < size) return null;
        cx = Math.max(left + size / 2, Math.min(right - size / 2, cx));
        cy = Math.max(top + size / 2, Math.min(bottom - size / 2, cy));
        float[] preferred = {cx - size / 2, cy - size / 2, cx + size / 2, cy + size / 2};
        if (fits(preferred, occupied, gap) && fits(preferred, reserved, gap)) return preferred;
        float[] best = null;
        float score = Float.POSITIVE_INFINITY;
        for (float y = top; y <= bottom - size + .01f; y += step) for (float x = left; x <= right - size + .01f; x += step) {
            float distance = (x + size / 2 - cx) * (x + size / 2 - cx) + (y + size / 2 - cy) * (y + size / 2 - cy);
            if (distance >= score) continue;
            float[] candidate = {x, y, x + size, y + size};
            if (fits(candidate, occupied, gap) && fits(candidate, reserved, gap)) { best = candidate; score = distance; }
        }
        return best;
    }

    /** The right thumb's combat cluster, moved as one group so muscle memory survives HUD clearance. */
    static final int[] CLUSTER = {FIRE, ALT, JUMP, ZOOM, WEAPON, CARDS, PREVIOUS_WEAPON, NEXT_WEAPON};
    /** Largest shared cluster shift as a fraction of the safe area. */
    static final float MAX_SHIFT_X = .15f, MAX_SHIFT_Y = .30f;
    static boolean clustered(int control) {
        return (control >= FIRE && control <= WEAPON) || control == PREVIOUS_WEAPON || control == NEXT_WEAPON;
    }
    /** A manual position on any of the six original combat controls disables their shared shift. */
    static boolean canShiftCluster(float[] customX) {
        for (int control = FIRE; control <= WEAPON; ++control)
            if (!Float.isNaN(customX[control])) return false;
        return true;
    }
    static boolean hiddenByDefault(int control) {
        return control == SCORES || (control >= WEAPON1 && control <= MOVE_RIGHT);
    }

    /** An edge-aligned button accepts the strip between its round icon and the screen edge. */
    static float hitDistance(float x, float y, float cx, float cy, float radius, float width, float height, float slop) {
        float dx = x - cx, dy = y - cy;
        if ((cx - radius <= slop && dx < 0) || (cx + radius >= width - slop && dx > 0)) dx = 0;
        if ((cy - radius <= slop && dy < 0) || (cy + radius >= height - slop && dy > 0)) dy = 0;
        return (float)Math.hypot(dx, dy);
    }

    /**
     * Smallest shared shift {dx,dy} of the given squares which keeps them inside
     * the area and clear of reserved rectangles: a vertical correction first,
     * then sideways toward the screen centre. Null without a fitting shift.
     */
    static float[] clusterShift(List<float[]> squares, float left, float top, float right, float bottom,
                                List<float[]> reserved, float gap, float step, boolean leftHanded) {
        if (squares.isEmpty() || !(step > 0)) return new float[]{0, 0};
        float minX = Float.POSITIVE_INFINITY, minY = Float.POSITIVE_INFINITY;
        float maxX = Float.NEGATIVE_INFINITY, maxY = Float.NEGATIVE_INFINITY;
        for (float[] r : squares) { minX = Math.min(minX, r[0]); minY = Math.min(minY, r[1]); maxX = Math.max(maxX, r[2]); maxY = Math.max(maxY, r[3]); }
        float loX = left - minX, hiX = right - maxX, loY = top - minY, hiY = bottom - maxY;
        if (loX > hiX + .01f || loY > hiY + .01f) return null;
        // Inward only, and never so far that the cluster leaves its thumb.
        float maxDx = MAX_SHIFT_X * (right - left), maxDy = MAX_SHIFT_Y * (bottom - top);
        if (leftHanded) { loX = Math.max(loX, 0); hiX = Math.min(hiX, maxDx); }
        else { hiX = Math.min(hiX, 0); loX = Math.max(loX, -maxDx); }
        loY = Math.max(loY, -maxDy); hiY = Math.min(hiY, maxDy);
        if (loX > hiX + .01f || loY > hiY + .01f) return null;
        float dx0 = Math.max(loX, Math.min(hiX, 0)), dy0 = Math.max(loY, Math.min(hiY, 0));
        float[] best = null;
        float score = Float.POSITIVE_INFINITY;
        if (shiftFits(squares, dx0, dy0, reserved, gap)) return new float[]{dx0, dy0};
        for (float dy = loY; dy <= hiY + .01f; dy += step) {
            float s = dy * dy;
            if (s < score && shiftFits(squares, dx0, dy, reserved, gap)) { score = s; best = new float[]{dx0, dy}; }
        }
        if (best != null) return best;
        for (float dy = loY; dy <= hiY + .01f; dy += step) for (float dx = loX; dx <= hiX + .01f; dx += step) {
            float s = dx * dx * 4 + dy * dy;
            if (s < score && shiftFits(squares, dx, dy, reserved, gap)) { score = s; best = new float[]{dx, dy}; }
        }
        return best;
    }
    private static boolean shiftFits(List<float[]> squares, float dx, float dy, List<float[]> reserved, float gap) {
        if (reserved == null) return true;
        for (float[] r : squares) {
            float[] moved = {r[0] + dx, r[1] + dy, r[2] + dx, r[3] + dy};
            for (float[] other : reserved) if (overlaps(moved, other, gap)) return false;
        }
        return true;
    }
}
