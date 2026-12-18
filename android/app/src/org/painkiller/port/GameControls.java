package org.painkiller.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.WindowInsets;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * The touch layer of the UT3 port, adapted to Painkiller. Controls show only while the world
 * owns input; the engine's own screens (menus, the level map, the tarot board, movies) get a
 * pointer that presses under the finger and releases where it lifts.
 *
 * Everything goes to the game as its own commands (android/host/pk_port.c): the held actions
 * through INP.Action, the stick as the eight movement directions, the look as mouse counts.
 * Nothing imitates a wheel or keys.
 */
final class GameControls extends View {
    /** Control behaviours beyond TouchInput's held action bits. */
    private static final int WEAPON = -5;
    private static final int UI_ACTION = -6;
    private static final int DIRECTION = -7;
    private static final int ACCENT = 0xFFE0452B;
    /** Context modes (pk_port.c): nothing, the world, the engine's pointer screens. */
    private static final int MODE_NONE = 1, MODE_WORLD = 2, MODE_POINTER = 3;
    private static final long SCORES_TAP_MS = 300;
    /** Mouse counts of DIInputSystem::MouseTick per degree of look at the game's default mouse
     *  sensitivity; the look setting below is in degrees per dp of finger travel. */
    static final float COUNTS_PER_DEGREE = 3.1f;
    static final float DEFAULT_TOUCH_LOOK = 2.2f / COUNTS_PER_DEGREE;
    /** Layout keys of earlier builds used other controls and coordinates. */
    private static final int LAYOUT_VERSION = 5;

    interface Host {
        void showLayoutEditor(GameControls controls);
        void refreshLayoutEditor();
        void closeLayoutEditor();
        /** Opens the port's pause options; return true when it handled the gesture. */
        boolean pauseOptions();
    }

    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Rect safe = new Rect();
    private final float[] controlX = new float[TouchLayout.COUNT], controlY = new float[TouchLayout.COUNT],
        controlR = new float[TouchLayout.COUNT], customX = new float[TouchLayout.COUNT],
        customY = new float[TouchLayout.COUNT], customSize = new float[TouchLayout.COUNT];
    private final boolean[] hidden = new boolean[TouchLayout.COUNT];
    private final int[] buttonOpacity = new int[TouchLayout.COUNT];
    private float[] savedX, savedY, savedSize;
    private boolean[] savedHidden;
    private int[] savedOpacity;
    private final boolean[] shown = new boolean[TouchLayout.COUNT];
    private final ArrayList<float[]> occupied = new ArrayList<>(), reserved = new ArrayList<>();
    private final TouchInput input;
    private Host host;
    private Runnable backAction;
    private float dp, scale = 1, layoutScale = 1, opacity = .65f, sensitivity = DEFAULT_TOUCH_LOOK, zoomGain = .5f;
    private float hudScale = 1;
    private boolean playing, editing, leftHanded, invertY, touchVisible = true, staticStick, excludeLogged;
    private boolean weaponWheel, weaponSwipe, weaponButtons;
    private int weaponTap;
    private boolean zoomAvailable;
    private boolean layoutDirty = true;
    private boolean fullScreenLayout;
    private long cursorContext = MODE_NONE;
    private int menuId = -1, edgeId = -1;
    private float edgeX, edgeY;
    // Layout editor: the selected control and its active drag.
    private int editId = -1, editControl = -1;
    private float editDX, editDY;
    private int pinchId = -1;
    private float pinchSpan, pinchSize;
    private final WeaponGesture weapon = new WeaponGesture();
    private int weaponState;
    private final GameActivity activity;
    private final String[] stockNames = new String[WeaponGesture.SLOT_COUNT];
    private final String[][] stockNameLines = new String[WeaponGesture.SLOT_COUNT][];
    // Scores: held shows while held, a tap keeps them shown until the next tap.
    private int scoresId = -1, swallowed = -1;
    private long scoresTime;
    // Pause: a tap opens the game's menu, a long press the layout editor.
    private int pauseId = -1;
    private final int[] visualBefore = new int[3], visualAfter = new int[3];

    private final Runnable contextPoll = new Runnable() {
        @Override public void run() { syncContext(); postDelayed(this, 100); }
    };
    private final Runnable pauseHold = new Runnable() {
        @Override public void run() {
            if (pauseId >= 0 && playing && !editing) {
                if (host != null && host.pauseOptions()) { swallowed = pauseId; pauseId = -1; return; }
                pauseId = -1;
                editLayout();
                haptic(HapticFeedbackConstants.LONG_PRESS);
            }
        }
    };

    private final AutoJump autoJump = new AutoJump(GameActivity::nativeAutoJump);

    GameControls(GameActivity activity) {
        super(activity);
        this.activity = activity;
        refreshLanguage();
        setFocusable(true);
        setFocusableInTouchMode(true);
        setHapticFeedbackEnabled(true);
        setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_YES);
        input = new TouchInput(new TouchInput.Sink() {
            @Override public void submit(float x, float y, float dx, float dy, int held) {
                if (!GameActivity.nativeTouch(x, y, dx, dy, autoJump.filter(held, SystemClock.uptimeMillis()), cursorContext)) { input.cancel(); syncContext(); }
            }
            @Override public void reset() { autoJump.reset(); GameActivity.nativeTouchReset(); }
        });
        reloadSettings();
    }

    void autoJumpMode(int mode) { autoJump.mode(mode); }

    void setHost(Host host) { this.host = host; }
    /** The context changed (PhysicalInput captures or frees the mouse). */
    interface ContextListener { void changed(long context); }
    private ContextListener contextListener;
    private Runnable captureLost;
    void setContextListener(ContextListener listener) { contextListener = listener; }
    void setCaptureLost(Runnable action) { captureLost = action; }
    @Override public void onPointerCaptureChange(boolean hasCapture) {
        super.onPointerCaptureChange(hasCapture);
        if (!hasCapture && captureLost != null) captureLost.run();
    }
    /** A horizontal swipe from the screen edge inside the band kept from the system: Back. */
    void setBackAction(Runnable action) { backAction = action; }

    private SharedPreferences prefs() { return getContext().getSharedPreferences("port", Context.MODE_PRIVATE); }

    static int lookPercent(SharedPreferences prefs) {
        int legacy = Math.round(prefs.getFloat("touchLook", .22f) / .22f * 100);
        return Math.max(20, Math.min(300, prefs.getInt("touchLookPct", legacy)));
    }

    void reloadSettings() {
        release();
        dp = getResources().getDisplayMetrics().density;
        SharedPreferences p = prefs();
        fullScreenLayout = p.getBoolean("touchFullScreenLayout", false);
        int layoutVersion = p.getInt("touchLayout", 0);
        if (layoutVersion < LAYOUT_VERSION) {
            SharedPreferences.Editor editor = p.edit();
            if (layoutVersion < 2) {
                for (String key : p.getAll().keySet())
                    if (key.startsWith("touchX") || key.startsWith("touchY") || key.startsWith("touchSize") ||
                        key.startsWith("touchHidden") || key.equals("touchSensitivity")) editor.remove(key);
            } else if (layoutVersion == 2) {
                editor.remove("touchX" + TouchLayout.NAMES[TouchLayout.PAUSE]);
                editor.remove("touchY" + TouchLayout.NAMES[TouchLayout.PAUSE]);
            }
            if (layoutVersion == 4) {
                // Version 4 forced Flashlight visible; hide it again until the player enables it.
                String flashlight = TouchLayout.NAMES[TouchLayout.FLASHLIGHT];
                editor.remove("touchX" + flashlight);
                editor.remove("touchY" + flashlight);
                editor.putBoolean("touchHidden" + flashlight, true);
            }
            editor.putInt("touchLayout", LAYOUT_VERSION).commit();
        }
        sensitivity = DEFAULT_TOUCH_LOOK * lookPercent(p) / 100f;
        hudScale = clamp(p.getInt("hudScale", 100) / 100f, .5f, 2f);
        zoomGain = clamp(p.getFloat("touchZoomLook", .5f), .1f, 3);
        scale = clamp(p.getFloat("touchScale", 1), .65f, 1.6f);
        opacity = clamp(p.getFloat("touchOpacity", .65f), .2f, 1);
        touchVisible = p.getBoolean("touchVisible", true);
        weaponWheel = p.getBoolean("weaponWheel", true);
        weaponSwipe = p.getBoolean("weaponSwipe", true);
        weaponButtons = p.getBoolean("weaponButtons", true);
        weaponTap = p.getInt("weaponTap", WeaponGesture.TAP_LAST);
        leftHanded = p.getBoolean("touchLeft", false);
        invertY = p.getBoolean("touchInvertY", false);
        staticStick = p.getBoolean("touchStaticStick", false);
        input.acceleration(p.getBoolean("touchAcceleration", true));
        for (int i = 0; i < TouchLayout.COUNT; ++i) {
            float x = p.getFloat("touchX" + TouchLayout.NAMES[i], Float.NaN), y = p.getFloat("touchY" + TouchLayout.NAMES[i], Float.NaN);
            if (x >= 0 && x <= 1 && y >= 0 && y <= 1) { customX[i] = x; customY[i] = y; }
            else customX[i] = customY[i] = Float.NaN;
            customSize[i] = p.getFloat("touchSize" + TouchLayout.NAMES[i], Float.NaN);
            hidden[i] = p.getBoolean("touchHidden" + TouchLayout.NAMES[i], TouchLayout.hiddenByDefault(i));
            if (!editing) {
                int percent = p.getInt("touchButtonOpacity" + TouchLayout.NAMES[i], 100);
                buttonOpacity[i] = Math.max(0, Math.min(100, percent));
            }
        }
        input.density(dp);
        configureInput();
        layoutDirty = true;
        invalidate();
    }

    void refreshLanguage() {
        // Primary names in the stock language tables (696, 460, 462, 464, 466, 830, 828).
        String[] names = {
            activity.say("Painkiller", "Пэйнкиллер", "Painkiller", "Painkiller", "Painkiller", "Painkiller", "Painkiller", "Painkiller"),
            activity.say("Shotgun", "Дробовик", "Schrotflinte", "Fusil à pompe", "Fucile", "Fusil", "Brokovnice", "Strzelba"),
            activity.say("Stakegun", "Коломёт", "Bolzenwerfer", "Lance-pieu", "Lanciadardi", "Lanzaestacas", "Kolíkovač", "Kołkownica"),
            activity.say("Rocket Launcher", "Ракетная установка", "Raketenwerfer", "Lance-roquette", "Lanciarazzi", "Lanzacohetes", "Raketomet", "Rakietnica"),
            activity.say("Driver", "Драйвер", "Driver", "Shuriken", "Driver", "Driver", "Vrhač hvězdic", "Shurikeny"),
            activity.say("SMG", "Автомат", "Gewehr", "Mitraillette", "SMG", "SMG", "SMG", "Peem"),
            activity.say("Bolt Gun", "Крепёжный пистолет", "Bolzenschleuder", "Lance-clous", "Sparadardi", "Lanzahierros", "Bolt Gun", "Bełtacz"),
        };
        for (int slot = 0; slot < names.length; ++slot) {
            stockNames[slot] = names[slot];
            stockNameLines[slot] = names[slot].split(" ", 2);
        }
        setContentDescription(activity.say(
            "Touch controls. Drag on the right to look around. Drag on the fire button to aim while firing.",
            "Сенсорное управление. Ведите пальцем справа для обзора; ведите по кнопке огня, чтобы целиться при стрельбе.",
            "Touch-Steuerung. Wische rechts zum Umsehen. Ziehe auf der Feuertaste, um beim Schießen zu zielen.",
            "Commandes tactiles. Glissez le doigt à droite pour regarder. Glissez sur le bouton de tir pour viser en tirant.",
            "Comandi touch. Scorri a destra per guardarti intorno. Scorri sul pulsante di fuoco per mirare mentre spari.",
            "Controles táctiles. Desliza a la derecha para mirar. Desliza sobre el botón de disparo para apuntar al disparar.",
            "Dotykové ovládání. Tažením vpravo se rozhlédnete. Tažením po tlačítku střelby míříte při střelbě.",
            "Sterowanie dotykowe. Przesuwaj palcem po prawej stronie, aby się rozglądać. Przesuwaj po przycisku strzału, aby celować podczas strzelania."));
        invalidate();
    }

    private static float clamp(float value, float minimum, float maximum) {
        return Float.isNaN(value) ? minimum : Math.max(minimum, Math.min(maximum, value));
    }

    void release() {
        cancelPause();
        if (input != null) input.cancel();
        menuId = editId = pinchId = edgeId = -1;
        if (!editing) editControl = -1;
        weapon.cancel();
        scoresId = swallowed = -1;
        invalidate();
    }

    boolean isEditing() { return editing; }

    void editLayout() {
        if (editing) return;
        if (layoutDirty) buildLayout();
        release();
        editing = true;
        layoutDirty = true;
        savedX = customX.clone(); savedY = customY.clone(); savedSize = customSize.clone(); savedHidden = hidden.clone();
        savedOpacity = buttonOpacity.clone();
        editControl = TouchLayout.FIRE;
        if (host != null) host.showLayoutEditor(this);
        invalidate();
        announceForAccessibility(activity.say(
            "Drag the buttons. Tap Save to keep the layout.",
            "Перетащите кнопки. Нажмите «Сохранить» для сохранения раскладки.",
            "Ziehe die Tasten. Tippe auf Speichern, um die Anordnung zu übernehmen.",
            "Déplacez les boutons. Touchez Enregistrer pour conserver la disposition.",
            "Trascina i pulsanti. Tocca Salva per conservare la disposizione.",
            "Arrastra los botones. Toca Guardar para conservar la disposición.",
            "Přetáhněte tlačítka. Klepnutím na Uložit uložíte rozložení.",
            "Przeciągnij przyciski. Dotknij Zapisz, aby zachować układ."));
    }

    /** Back while editing: as «Отмена». */
    boolean handleBack() {
        if (editing) { endLayoutEditor(false); return true; }
        return false;
    }

    private void finishEditing() {
        release();
        editing = false;
        layoutDirty = true;
        if (host != null) host.closeLayoutEditor();
        SharedPreferences.Editor p = prefs().edit();
        for (int i = 0; i < TouchLayout.COUNT; ++i) {
            String name = TouchLayout.NAMES[i];
            if (Float.isNaN(customX[i])) { p.remove("touchX" + name); p.remove("touchY" + name); }
            else { p.putFloat("touchX" + name, customX[i]); p.putFloat("touchY" + name, customY[i]); }
            if (Float.isFinite(customSize[i])) p.putFloat("touchSize" + name, customSize[i]);
            else p.remove("touchSize" + name);
            p.putBoolean("touchHidden" + name, hidden[i]);
            if (buttonOpacity[i] == 100) p.remove("touchButtonOpacity" + name);
            else p.putInt("touchButtonOpacity" + name, buttonOpacity[i]);
        }
        p.commit();
        invalidate();
    }

    int editSelection() { return editControl; }
    float editSize() { return buttonSize(editControl) / dp; }
    boolean editHidden() { return editControl >= 0 && hidden[editControl]; }
    void editSelect(int control) { editControl = control; layoutDirty = true; invalidate(); }
    void editSize(float diameter) {
        if (editControl < 0) return;
        customSize[editControl] = clamp(diameter, TouchLayout.MIN_DP, 200);
        configureInput();
        layoutDirty = true;
        invalidate();
    }
    void editHidden(boolean value) { if (editControl >= 0) hidden[editControl] = value; layoutDirty = true; invalidate(); }
    int editOpacity(int control) { return buttonOpacity[control]; }
    void editOpacity(int control, int percent) { buttonOpacity[control] = percent; }
    void resetEditedLayout() {
        Arrays.fill(customX, Float.NaN); Arrays.fill(customY, Float.NaN);
        Arrays.fill(customSize, Float.NaN);
        Arrays.fill(buttonOpacity, 100);
        for (int i = 0; i < TouchLayout.COUNT; ++i) hidden[i] = TouchLayout.hiddenByDefault(i);
        layoutDirty = true;
        invalidate();
    }
    void endLayoutEditor(boolean save) {
        if (!editing) return;
        if (save) { finishEditing(); return; }
        System.arraycopy(savedX, 0, customX, 0, customX.length); System.arraycopy(savedY, 0, customY, 0, customY.length);
        System.arraycopy(savedSize, 0, customSize, 0, customSize.length); System.arraycopy(savedHidden, 0, hidden, 0, hidden.length);
        System.arraycopy(savedOpacity, 0, buttonOpacity, 0, buttonOpacity.length);
        release();
        editing = false;
        layoutDirty = true;
        if (host != null) host.closeLayoutEditor();
        invalidate();
    }

    private float buttonSize(int control) {
        return control >= 0 && Float.isFinite(customSize[control]) ? clamp(customSize[control], TouchLayout.MIN_DP, 200) * dp :
            TouchLayout.size(Math.max(0, control), dp, layoutScale);
    }
    private float stickRadius() { return buttonSize(TouchLayout.STICK) * .5f; }
    private void configureInput() {
        float countsPerPixel = sensitivity * COUNTS_PER_DEGREE / Math.max(.5f, dp);
        input.configure(stickRadius(), countsPerPixel, zoomGain, invertY);
    }
    private float[] stickAnchor() {
        int c = TouchLayout.STICK;
        if (Float.isFinite(customX[c]))
            return new float[]{(leftHanded ? 1 - customX[c] : customX[c]) * getWidth(), customY[c] * getHeight()};
        return TouchLayout.anchor(c, safe.left, safe.top, getWidth() - safe.right, getHeight() - safe.bottom, dp, layoutScale, leftHanded);
    }

    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        release();
        int left = insets.getSystemWindowInsetLeft(), top = insets.getSystemWindowInsetTop();
        int right = insets.getSystemWindowInsetRight(), bottom = insets.getSystemWindowInsetBottom();
        if (android.os.Build.VERSION.SDK_INT >= 28 && insets.getDisplayCutout() != null) {
            android.view.DisplayCutout cut = insets.getDisplayCutout();
            left = Math.max(left, cut.getSafeInsetLeft()); top = Math.max(top, cut.getSafeInsetTop());
            right = Math.max(right, cut.getSafeInsetRight()); bottom = Math.max(bottom, cut.getSafeInsetBottom());
        }
        safe.set(left, top, right, bottom);
        layoutDirty = true;
        excludeBackGesture();
        invalidate();
        return super.onApplyWindowInsets(insets);
    }
    @Override protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
        release();
        layoutDirty = true;
        super.onSizeChanged(width, height, oldWidth, oldHeight);
        excludeBackGesture();
    }
    @Override public void onWindowFocusChanged(boolean value) {
        super.onWindowFocusChanged(value);
        if (!value) release();
    }
    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        post(contextPoll);
    }
    @Override protected void onDetachedFromWindow() {
        removeCallbacks(contextPoll);
        release();
        super.onDetachedFromWindow();
    }

    private void syncContext() {
        long context = GameActivity.nativeTouchContext();
        boolean zoom = (context & 3) == MODE_WORLD && GameActivity.nativeTouchZoomSupported();
        if (zoom != zoomAvailable) {
            zoomAvailable = zoom;
            layoutDirty = true;
            invalidate();
        }
        input.zoomed((context & 3) == MODE_WORLD && (GameActivity.nativeAimState() & 1) != 0);
        if (weapon.wheel && context == cursorContext) {
            int state = GameActivity.nativeWeaponState();
            if (state != weaponState) {
                weaponState = state;
                weapon.updateSelection(state);
                invalidate();
            }
        }
        if (context == cursorContext) return;
        cursorContext = context;
        if (contextListener != null) contextListener.changed(context);
        boolean wasPlaying = playing;
        release();
        playing = (context & 3) == MODE_WORLD;
        if (wasPlaying != playing) layoutDirty = true;
        invalidate();
    }

    private float width() { return Math.max(1, getWidth() - safe.left - safe.right); }
    private float height() { return Math.max(1, getHeight() - safe.top - safe.bottom); }

    /** What a control does; 0 hides it. */
    private int action(int control) {
        if (control >= TouchLayout.WEAPON1 && control <= TouchLayout.WEAPON14)
            return TouchInput.WEAPON1 << (control - TouchLayout.WEAPON1);
        switch (control) {
        case TouchLayout.FIRE: case TouchLayout.FIRE2: return TouchInput.FIRE;
        case TouchLayout.ALT: case TouchLayout.ALT2: return TouchInput.ALT;
        case TouchLayout.JUMP: return TouchInput.JUMP;
        case TouchLayout.ZOOM: return zoomAvailable || editing ? TouchInput.ZOOM : 0;
        case TouchLayout.CARDS: return TouchInput.CARDS;
        case TouchLayout.WEAPON: return weaponWheel || weaponSwipe || weaponTap != WeaponGesture.TAP_OFF ? WEAPON : 0;
        case TouchLayout.PREVIOUS_WEAPON: return weaponButtons ? TouchInput.PREVIOUS : 0;
        case TouchLayout.NEXT_WEAPON: return weaponButtons ? TouchInput.NEXT : 0;
        case TouchLayout.PAUSE: return TouchInput.PAUSE;
        case TouchLayout.SCORES: return TouchInput.SCORES;
        case TouchLayout.ROCKET_JUMP: return TouchInput.ROCKET_JUMP;
        case TouchLayout.FORWARD_ROCKET_JUMP: return TouchInput.FORWARD_ROCKET_JUMP;
        case TouchLayout.COMBO_FIRE: return TouchInput.COMBO_FIRE;
        case TouchLayout.BEST_WEAPON1: return TouchInput.BEST_WEAPON1;
        case TouchLayout.BEST_WEAPON2: return TouchInput.BEST_WEAPON2;
        case TouchLayout.SELECT_BEST1: return TouchInput.SELECT_BEST1;
        case TouchLayout.SELECT_BEST2: return TouchInput.SELECT_BEST2;
        case TouchLayout.QUICK_SAVE: return TouchInput.QUICK_SAVE;
        case TouchLayout.QUICK_LOAD: return TouchInput.QUICK_LOAD;
        case TouchLayout.UI_PAUSE: case TouchLayout.SCREENSHOT: case TouchLayout.SAY_ALL:
        case TouchLayout.SAY_TEAM: case TouchLayout.FLASHLIGHT: return UI_ACTION;
        case TouchLayout.MOVE_FORWARD: case TouchLayout.MOVE_BACK:
        case TouchLayout.MOVE_LEFT: case TouchLayout.MOVE_RIGHT: return DIRECTION;
        default: return 0;
        }
    }
    private boolean visible(int control) {
        if (editing) return !hidden[control] || control == editControl;
        if (!touchVisible || !playing || control == TouchLayout.STICK) return false;
        return !hidden[control] && action(control) != 0;
    }
    private int icon(int control) {
        if (control >= TouchLayout.WEAPON1 && control <= TouchLayout.WEAPON14) return TouchIcons.WEAPON;
        switch (control) {
        case TouchLayout.FIRE: case TouchLayout.FIRE2: return TouchIcons.FIRE;
        case TouchLayout.ALT: case TouchLayout.ALT2: return TouchIcons.ALT;
        case TouchLayout.JUMP: return TouchIcons.JUMP;
        case TouchLayout.ZOOM: return TouchIcons.ZOOM;
        case TouchLayout.CARDS: return TouchIcons.CARDS;
        case TouchLayout.WEAPON: return TouchIcons.WEAPON;
        case TouchLayout.PREVIOUS_WEAPON: return TouchIcons.PREVIOUS_WEAPON;
        case TouchLayout.NEXT_WEAPON: return TouchIcons.NEXT_WEAPON;
        case TouchLayout.PAUSE: return TouchIcons.PAUSE;
        case TouchLayout.SCORES: return TouchIcons.SCORES;
        case TouchLayout.FLASHLIGHT: return TouchIcons.FLASHLIGHT;
        default: return TouchIcons.MORE;
        }
    }
    String label(int control) {
        if (control >= TouchLayout.WEAPON1 && control <= TouchLayout.WEAPON14) return activity.say("Weapon slot ", "Слот оружия ",
            "Waffenplatz ", "Emplacement d’arme ", "Slot arma ",
            "Ranura de arma ", "Pozice zbraně ", "Pole broni ") + (control - TouchLayout.WEAPON1 + 1);
        switch (control) {
        case TouchLayout.FIRE: return activity.say("Fire", "Огонь",
            "Feuern", "Tir", "Fuoco",
            "Disparar", "Střelba", "Strzał");
        case TouchLayout.FIRE2: return activity.say("Off-hand fire", "Огонь второй рукой",
            "Feuer mit der zweiten Hand", "Tir de la seconde main", "Fuoco con la seconda mano",
            "Disparo con la otra mano", "Střelba druhou rukou", "Strzał drugą ręką");
        case TouchLayout.ALT: return activity.say("Alternate fire", "Альтернативный огонь",
            "Alternativfeuer", "Tir secondaire", "Fuoco alternativo",
            "Disparo alternativo", "Alternativní střelba", "Strzał alternatywny");
        case TouchLayout.ALT2: return activity.say("Off-hand alternate fire", "Альтернативный огонь второй рукой",
            "Alternativfeuer mit der zweiten Hand", "Tir secondaire de la seconde main", "Fuoco alternativo con la seconda mano",
            "Disparo alternativo con la otra mano", "Alternativní střelba druhou rukou", "Strzał alternatywny drugą ręką");
        case TouchLayout.JUMP: return activity.say("Jump", "Прыжок",
            "Springen", "Saut", "Salto",
            "Saltar", "Skok", "Skok");
        case TouchLayout.ZOOM: return activity.say("Zoom", "Приближение",
            "Zoom", "Zoom", "Zoom",
            "Zoom", "Přiblížení", "Przybliżenie");
        case TouchLayout.CARDS: return activity.say("Gold cards", "Золотые карты",
            "Goldkarten", "Cartes d’or", "Carte dorate",
            "Cartas doradas", "Zlaté karty", "Złote karty");
        case TouchLayout.WEAPON: return activity.say("Weapon", "Оружие",
            "Waffe", "Arme", "Arma",
            "Arma", "Zbraň", "Broń");
        case TouchLayout.PREVIOUS_WEAPON: return activity.say("Previous weapon", "Предыдущее оружие",
            "Vorige Waffe", "Arme précédente", "Arma precedente",
            "Arma anterior", "Předchozí zbraň", "Poprzednia broń");
        case TouchLayout.NEXT_WEAPON: return activity.say("Next weapon", "Следующее оружие",
            "Nächste Waffe", "Arme suivante", "Arma successiva",
            "Arma siguiente", "Další zbraň", "Następna broń");
        case TouchLayout.PAUSE: return activity.say("Menu", "Меню",
            "Menü", "Menu", "Menu",
            "Menú", "Nabídka", "Menu");
        case TouchLayout.SCORES: return activity.say("Scoreboard", "Результаты",
            "Punktestand", "Scores", "Punteggi",
            "Marcador", "Výsledky", "Wyniki");
        case TouchLayout.ROCKET_JUMP: return activity.say("Rocket jump", "Ракетный прыжок",
            "Raketensprung", "Saut à la roquette", "Salto con razzo",
            "Salto con cohete", "Raketový skok", "Skok rakietowy");
        case TouchLayout.FORWARD_ROCKET_JUMP: return activity.say("Forward rocket jump", "Ракетный прыжок вперёд",
            "Raketensprung nach vorn", "Saut avant à la roquette", "Salto in avanti con razzo",
            "Salto hacia delante con cohete", "Raketový skok vpřed", "Skok rakietowy w przód");
        case TouchLayout.COMBO_FIRE: return activity.say("Combo fire", "Комбинированный огонь",
            "Kombofeuer", "Tir combiné", "Fuoco combinato",
            "Disparo combinado", "Kombinovaná střelba", "Strzał kombinowany");
        case TouchLayout.BEST_WEAPON1: return activity.say("Best weapon 1", "Лучшее оружие 1",
            "Beste Waffe 1", "Meilleure arme 1", "Arma migliore 1",
            "Mejor arma 1", "Nejlepší zbraň 1", "Najlepsza broń 1");
        case TouchLayout.BEST_WEAPON2: return activity.say("Best weapon 2", "Лучшее оружие 2",
            "Beste Waffe 2", "Meilleure arme 2", "Arma migliore 2",
            "Mejor arma 2", "Nejlepší zbraň 2", "Najlepsza broń 2");
        case TouchLayout.SELECT_BEST1: return activity.say("Select best weapon 1", "Выбрать лучшее 1",
            "Beste Waffe 1 wählen", "Choisir la meilleure arme 1", "Seleziona arma migliore 1",
            "Elegir mejor arma 1", "Vybrat nejlepší zbraň 1", "Wybierz najlepszą broń 1");
        case TouchLayout.SELECT_BEST2: return activity.say("Select best weapon 2", "Выбрать лучшее 2",
            "Beste Waffe 2 wählen", "Choisir la meilleure arme 2", "Seleziona arma migliore 2",
            "Elegir mejor arma 2", "Vybrat nejlepší zbraň 2", "Wybierz najlepszą broń 2");
        case TouchLayout.QUICK_SAVE: return activity.say("Quick save", "Быстрое сохранение",
            "Schnellspeichern", "Sauvegarde rapide", "Salvataggio rapido",
            "Guardado rápido", "Rychlé uložení", "Szybki zapis");
        case TouchLayout.QUICK_LOAD: return activity.say("Quick load", "Быстрая загрузка",
            "Schnellladen", "Chargement rapide", "Caricamento rapido",
            "Carga rápida", "Rychlé načtení", "Szybkie wczytanie");
        case TouchLayout.UI_PAUSE: return activity.say("Pause game", "Приостановить игру",
            "Spiel pausieren", "Mettre en pause", "Metti in pausa",
            "Pausar partida", "Pozastavit hru", "Wstrzymaj grę");
        case TouchLayout.SCREENSHOT: return activity.say("Screenshot", "Снимок экрана",
            "Bildschirmfoto", "Capture d’écran", "Schermata",
            "Captura de pantalla", "Snímek obrazovky", "Zrzut ekranu");
        case TouchLayout.SAY_ALL: return activity.say("Chat with everyone", "Сообщение всем",
            "Nachricht an alle", "Discussion générale", "Chat con tutti",
            "Chat general", "Chat se všemi", "Czat ogólny");
        case TouchLayout.SAY_TEAM: return activity.say("Team chat", "Сообщение команде",
            "Teamchat", "Discussion d’équipe", "Chat di squadra",
            "Chat de equipo", "Týmový chat", "Czat drużynowy");
        case TouchLayout.FLASHLIGHT: return activity.say("Flashlight", "Фонарик",
            "Taschenlampe", "Lampe torche", "Torcia",
            "Linterna", "Svítilna", "Latarka");
        case TouchLayout.MOVE_FORWARD: return activity.say("Move forward", "Движение вперёд",
            "Vorwärts", "Avancer", "Avanza",
            "Avanzar", "Vpřed", "Do przodu");
        case TouchLayout.MOVE_BACK: return activity.say("Move backward", "Движение назад",
            "Rückwärts", "Reculer", "Indietreggia",
            "Retroceder", "Vzad", "Do tyłu");
        case TouchLayout.MOVE_LEFT: return activity.say("Move left", "Движение влево",
            "Nach links", "Aller à gauche", "Spostati a sinistra",
            "Moverse a la izquierda", "Doleva", "W lewo");
        case TouchLayout.MOVE_RIGHT: return activity.say("Move right", "Движение вправо",
            "Nach rechts", "Aller à droite", "Spostati a destra",
            "Moverse a la derecha", "Doprava", "W prawo");
        default: return activity.say("Movement stick", "Стик движения",
            "Bewegungsstick", "Stick de déplacement", "Stick di movimento",
            "Palanca de movimiento", "Páčka pohybu", "Drążek ruchu");
        }
    }
    private String accessibilityLabel(int control) {
        switch (control) {
        case TouchLayout.WEAPON:
            return activity.say("Weapon.", "Оружие.",
                "Waffe.", "Arme.", "Arma.",
                "Arma.", "Zbraň.", "Broń.") +
                (weaponWheel ? activity.say(" Hold for the weapon wheel.", " Удерживайте для выбора из колеса.",
                    " Für das Waffenrad halten.", " Maintenez pour ouvrir la roue d’armes.", " Tieni premuto per la ruota delle armi.",
                    " Mantén pulsado para abrir la rueda de armas.", " Podržením otevřete kruh zbraní.", " Przytrzymaj, aby otworzyć koło broni.") : "") +
                (weaponSwipe ? activity.say(" Swipe left or right to cycle.", " Смахните влево или вправо для смены.",
                    " Zum Wechseln nach links oder rechts wischen.", " Glissez à gauche ou à droite pour changer d’arme.", " Scorri a sinistra o a destra per cambiare arma.",
                    " Desliza a la izquierda o a la derecha para cambiar de arma.", " Přejetím doleva nebo doprava přepnete zbraň.", " Przesuń w lewo lub w prawo, aby zmienić broń.") : "") +
                (weaponTap == WeaponGesture.TAP_LAST ? activity.say(" Tap for the last weapon.", " Коснитесь для возврата к последнему оружию.",
                    " Für die zuletzt benutzte Waffe antippen.", " Touchez pour reprendre la dernière arme utilisée.", " Tocca per l’ultima arma usata.",
                    " Toca para volver al arma anterior.", " Klepnutím vyberete poslední použitou zbraň.", " Dotknij, aby wrócić do ostatniej broni.") :
                    weaponTap == WeaponGesture.TAP_NEXT ? activity.say(" Tap for the next weapon.", " Коснитесь для следующего оружия.",
                        " Für die nächste Waffe antippen.", " Touchez pour passer à l’arme suivante.", " Tocca per l’arma successiva.",
                        " Toca para pasar al arma siguiente.", " Klepnutím vyberete další zbraň.", " Dotknij, aby wybrać następną broń.") : "");
        case TouchLayout.SCORES: return "Результаты: удерживайте для просмотра, касание закрепляет";
        case TouchLayout.PAUSE: return "Меню; долгое нажатие — расстановка кнопок";
        default: return label(control);
        }
    }

    private void migrateLayoutCoordinates() {
        if (fullScreenLayout || getWidth() <= 0 || getHeight() <= 0) return;
        SharedPreferences.Editor editor = prefs().edit();
        for (int c = 0; c < TouchLayout.COUNT; ++c) {
            if (!Float.isFinite(customX[c])) continue;
            boolean mirror = leftHanded && TouchLayout.mirrorsCustomX(c);
            float nx = mirror ? 1 - customX[c] : customX[c];
            nx = (safe.left + nx * width()) / getWidth();
            customX[c] = mirror ? 1 - nx : nx;
            customY[c] = (safe.top + customY[c] * height()) / getHeight();
            editor.putFloat("touchX" + TouchLayout.NAMES[c], customX[c]);
            editor.putFloat("touchY" + TouchLayout.NAMES[c], customY[c]);
        }
        fullScreenLayout = true;
        editor.putBoolean("touchFullScreenLayout", true).commit();
    }

    private void buildLayout() {
        migrateLayoutCoordinates();
        layoutDirty = false;
        occupied.clear();
        reserved.clear();
        Arrays.fill(shown, false);
        layoutScale = TouchLayout.fitScale(scale, height() / dp);
        boolean gameplay = editing || playing;
        // The original HUD covers the whole surface; insets only bound the controls.
        if (gameplay) TouchLayout.reserveHud(pictureLeft(), pictureTop(),
            pictureLeft() + pictureWidth(), pictureTop() + pictureHeight(), reserved);
        if (playing && !editing && !hidden[TouchLayout.STICK]) {
            float[] at = stickAnchor();
            float r = stickRadius();
            reserved.add(new float[]{at[0] - r, at[1] - r, at[0] + r, at[1] + r});
        }
        float left = safe.left, top = safe.top, right = getWidth() - safe.right, bottom = getHeight() - safe.bottom;
        // Default arrows follow the shared HUD shift. A placed arrow keeps its own coordinates.
        float shiftX = 0, shiftY = 0;
        if (gameplay && TouchLayout.canShiftCluster(customX)) {
            ArrayList<float[]> squares = new ArrayList<>();
            for (int control : TouchLayout.CLUSTER) {
                if (!visible(control) || !Float.isNaN(customX[control])) continue;
                float size = buttonSize(control);
                float[] at = TouchLayout.anchor(control, left, top, right, bottom, dp, layoutScale, leftHanded);
                squares.add(new float[]{at[0] - size * .5f, at[1] - size * .5f, at[0] + size * .5f, at[1] + size * .5f});
            }
            float[] shift = TouchLayout.clusterShift(squares, left, top, right, bottom, reserved, 4 * dp, 4 * dp, leftHanded);
            if (shift != null) { shiftX = shift[0]; shiftY = shift[1]; }
        }
        for (int pass = 0; pass < 3; ++pass) for (int control : TouchLayout.ORDER) {
            boolean custom = gameplay && !Float.isNaN(customX[control]);
            // Place an automatic Flashlight after both custom and default controls.
            int placementPass = custom ? 0 : control == TouchLayout.FLASHLIGHT ? 2 : 1;
            if (pass != placementPass) continue;
            shown[control] = visible(control);
            if (!shown[control]) continue;
            float size = buttonSize(control);
            float[] at = TouchLayout.anchor(control, left, top, right, bottom, dp, layoutScale, leftHanded);
            if (custom) {
                float nx = leftHanded && TouchLayout.mirrorsCustomX(control) ? 1 - customX[control] : customX[control];
                at[0] = nx * getWidth();
                at[1] = customY[control] * getHeight();
            } else if (TouchLayout.clustered(control)) { at[0] += shiftX; at[1] += shiftY; }
            // A player's own placement is kept as dropped; defaults avoid it and the HUD.
            float[] r = custom ? TouchLayout.place(at[0], at[1], size, 0, 0, getWidth(), getHeight(), 4 * dp, 0, null, null) :
                TouchLayout.place(at[0], at[1], size, left, top, right, bottom, 4 * dp, 4 * dp, occupied, gameplay ? reserved : null);
            if (r == null && editing && control == editControl)
                r = TouchLayout.place(at[0], at[1], size, left, top, right, bottom, 4 * dp, 0, null, null);
            if (r == null) { shown[control] = false; continue; }
            occupied.add(r);
            controlX[control] = (r[0] + r[2]) * .5f;
            controlY[control] = (r[1] + r[3]) * .5f;
            controlR[control] = size * .5f;
        }
        configureInput();
        excludeBackGesture();
    }

    private int hit(float x, float y) {
        if (layoutDirty) buildLayout();
        if (editing && inside(editControl, x, y)) return editControl;
        int best = -1;
        float bestDistance = Float.POSITIVE_INFINITY;
        for (int c = 0; c < TouchLayout.COUNT; ++c) {
            if (!shown[c] || (c == TouchLayout.STICK && !editing)) continue;
            // A small slop helps fingertips; the nearest centre wins between neighbours.
            float distance = TouchLayout.hitDistance(x, y, controlX[c], controlY[c], controlR[c], getWidth(), getHeight(), 4 * dp);
            if (distance <= controlR[c] + 4 * dp && distance - controlR[c] < bestDistance) { best = c; bestDistance = distance - controlR[c]; }
        }
        return best;
    }
    private boolean inside(int control, float x, float y) {
        return control >= 0 && shown[control] && TouchLayout.hitDistance(x, y, controlX[control], controlY[control],
            controlR[control], getWidth(), getHeight(), 4 * dp) <= controlR[control] + 12 * dp;
    }
    private boolean movementZone(float x, float y) {
        float nx = (x - safe.left) / width(), ny = (y - safe.top) / height();
        return (leftHanded ? nx > .6f : nx < .4f) && ny > .35f;
    }
    private void haptic(int type) { performHapticFeedback(type); }

    @Override protected void onDraw(Canvas canvas) {
        if (layoutDirty) buildLayout();
        if (editing) canvas.drawColor(0x8C0B0D10);
        if (playing && touchVisible && !hidden[TouchLayout.STICK] && !editing) drawStick(canvas);
        for (int c = 0; c < TouchLayout.COUNT; ++c) if (shown[c]) drawControl(canvas, c);
        if (weapon.wheel) drawWeaponPicker(canvas);
    }
    private boolean pressed(int control) {
        int direction = direction(control);
        if (direction != 0) return input.directionHeld(direction);
        int a = action(control);
        if ((a > 0 || a == TouchInput.QUICK_LOAD) && (input.held() & a) != 0) return true;
        if (a == WEAPON) return weapon.pointer >= 0;
        if (control == TouchLayout.PAUSE) return pauseId >= 0;
        return editing && control == editControl;
    }
    private void drawControl(Canvas canvas, int c) {
        // Keep transparent controls visible and selectable in the arrangement preview.
        int percent = editing ? 100 : buttonOpacity[c];
        if (percent == 0) return;
        float x = controlX[c], y = controlY[c], r = controlR[c];
        boolean active = pressed(c);
        float level = editing && hidden[c] ? .25f : active || editing ? Math.max(.82f, opacity) : opacity;
        paint.setStyle(Paint.Style.FILL);
        if (active) {
            paint.setColor(scaleAlpha(0x55000000 | (ACCENT & 0xFFFFFF), percent));
            canvas.drawCircle(x, y, r + 3 * dp, paint);
        }
        paint.setColor(scaleAlpha(((int) (255 * level) << 24) | TouchIcons.BUTTON_RGB, percent));
        canvas.drawCircle(x, y, r, paint);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth((active ? 2.4f : 1.2f) * dp);
        paint.setColor(scaleAlpha(active ? ACCENT : ((int) (110 * level) << 24) | 0xFFFFFF, percent));
        canvas.drawCircle(x, y, r - paint.getStrokeWidth() * .5f, paint);
        int ink = active ? ACCENT : ((int) (255 * Math.min(1, .35f + level)) << 24) | 0xFFFFFF;
        if (c == TouchLayout.STICK) canvas.drawCircle(x, y, r * .35f, paint);
        else TouchIcons.draw(canvas, paint, icon(c), x, y, Math.min(34 * dp, r * 1.05f), scaleAlpha(ink, percent));
        if (c == TouchLayout.SCORES && input.latched(TouchInput.SCORES)) {
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(scaleAlpha(ACCENT, percent));
            canvas.drawCircle(x + r * .7f, y - r * .7f, 3.5f * dp, paint);
        }
        if (editing) drawText(canvas, label(c), x, y + r + 11 * dp, 11 * dp, Math.max(2 * r + 24 * dp, 80 * dp), 0xFFFFFFFF);
    }
    private static int scaleAlpha(int color, int percent) {
        return ((color >>> 24) * percent / 100 << 24) | (color & 0xFFFFFF);
    }
    private void drawStick(Canvas canvas) {
        float radius = stickRadius(), knob = radius * .37f;
        boolean moving = input.moving();
        float[] anchor = stickAnchor();
        float ax = moving ? input.anchorX() : anchor[0];
        float ay = moving ? input.anchorY() : anchor[1];
        float alpha = moving ? Math.max(.45f, opacity) : opacity * .22f;
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(2 * dp);
        paint.setColor(scaleAlpha(((int) (150 * alpha) << 24) | 0xFFFFFF, buttonOpacity[TouchLayout.STICK]));
        canvas.drawCircle(ax, ay, radius, paint);
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(scaleAlpha(((int) (140 * alpha) << 24) | 0xFFFFFF, buttonOpacity[TouchLayout.STICK]));
        canvas.drawCircle(ax + input.moveX() * radius * .7f, ay - input.moveY() * radius * .7f, knob, paint);
    }
    private void drawText(Canvas canvas, String value, float x, float y, float size, float maxWidth, int color) {
        if (value == null || value.isEmpty() || !(maxWidth > 0)) return;
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(color);
        paint.setTextAlign(Paint.Align.CENTER);
        paint.setTextSize(size);
        float measured = paint.measureText(value);
        if (measured > maxWidth) paint.setTextSize(size * maxWidth / measured);
        Paint.FontMetrics metrics = paint.getFontMetrics();
        canvas.drawText(value, x, y - (metrics.ascent + metrics.descent) * .5f, paint);
    }

    // ---------------------------------------------------------------- touch
    @Override public boolean onTouchEvent(MotionEvent event) {
        syncContext();
        int action = event.getActionMasked(), index = event.getActionIndex();
        if (action == MotionEvent.ACTION_CANCEL) { release(); return true; }
        if (editing) return editTouch(event);
        int id = event.getPointerId(index);
        float x = event.getX(index), y = event.getY(index);
        long time = event.getEventTime();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            pointerDown(id, x, y, time);
            invalidate();
        } else if (action == MotionEvent.ACTION_MOVE) {
            visualState(visualBefore);
            for (int sample = 0; sample <= event.getHistorySize(); ++sample) for (int p = 0; p < event.getPointerCount(); ++p) {
                boolean history = sample < event.getHistorySize();
                pointerMove(event.getPointerId(p), history ? event.getHistoricalX(p, sample) : event.getX(p),
                    history ? event.getHistoricalY(p, sample) : event.getY(p), history ? event.getHistoricalEventTime(sample) : time);
            }
            // A camera drag redraws nothing: this layer composes over the game every frame it changes.
            visualState(visualAfter);
            if (!java.util.Arrays.equals(visualBefore, visualAfter)) invalidate();
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            pointerUp(id, x, y, time);
            invalidate();
        }
        return true;
    }
    /** What a move can change on screen: held actions and the stick knob. */
    private void visualState(int[] out) {
        boolean moving = input.moving();
        out[0] = input.held();
        out[1] = moving ? Math.round(input.moveX() * 24) : Integer.MIN_VALUE;
        out[2] = moving ? Math.round(input.moveY() * 24) : 0;
    }

    private void pointerDown(int id, float x, float y, long time) {
        if ((cursorContext & 3) == MODE_NONE) return;
        boolean gameplay = playing && touchVisible;
        int control = TouchLayout.pressTarget(gameplay ? hit(x, y) : -1, gameplay && weaponSwipe,
            edgeId < 0 && inBackEdge(x, y), x - pictureLeft(), y - pictureTop(), pictureWidth(), pictureHeight(), hudScale);
        if (control == TouchLayout.AMMO_HUD) {
            if (weapon.pointer < 0)
                input.ammoDown(id, x, y, time, getWidth(), ViewConfiguration.get(getContext()).getScaledTouchSlop());
            else input.down(id, x, y, 0, TouchInput.LOOK, time);
            return;
        }
        if (control == TouchLayout.BACK_EDGE) { edgeId = id; edgeX = x; edgeY = y; return; }
        if (!playing) { uiDown(id, x, y); return; }
        if (!touchVisible) return;
        if (control >= 0) {
            int a = action(control);
            if (a == WEAPON) { weaponDown(id, x, y, time); return; }
            if (a == UI_ACTION) { GameActivity.nativeTouchUiAction(uiAction(control), cursorContext); swallowed = id; return; }
            if (a == DIRECTION) {
                if (input.down(id, x, y, 0, TouchInput.PASSIVE, time)) {
                    input.direction(id, direction(control));
                    haptic(HapticFeedbackConstants.VIRTUAL_KEY);
                }
                return;
            }
            if (a == TouchInput.SCORES) { scoresDown(id, x, y, time); return; }
            if (a == TouchInput.PAUSE) { pauseDown(id); return; }
            int role = control == TouchLayout.FIRE2 || control == TouchLayout.ALT2 ? TouchInput.MOVEMENT : TouchInput.BUTTON;
            if (input.down(id, x, y, a, role, time))
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);
            return;
        }
        if (resultsHudHit(x, y)) { scoresDown(id, x, y, time); return; }
        if (staticStick && !hidden[TouchLayout.STICK]) {
            float[] at = stickAnchor();
            if (Math.hypot(x - at[0], y - at[1]) <= stickRadius() * 1.25f) input.fixed(id, x, y, at[0], at[1], time);
            else input.down(id, x, y, 0, TouchInput.LOOK, time);
            return;
        }
        input.down(id, x, y, 0, movementZone(x, y) && !hidden[TouchLayout.STICK] ? TouchInput.MOVEMENT : TouchInput.LOOK, time);
    }
    private void pointerMove(int id, float x, float y, long time) {
        if (id == swallowed) return;
        if (id == edgeId) return;
        if (id == pauseId) { if (!inside(TouchLayout.PAUSE, x, y)) cancelPause(); return; }
        if (id == weapon.pointer) {
            int before = weapon.selected;
            weapon.move(x, y, weaponState);
            if (weapon.selected != before) {
                if (weapon.selected >= 0) haptic(HapticFeedbackConstants.CLOCK_TICK);
                invalidate();
            }
            return;
        }
        if (id == scoresId) return;
        if (id == menuId) { uiPointer(x, y); return; }
        if (playing) input.move(id, x, y, time);
    }
    private void pointerUp(int id, float x, float y, long time) {
        if (id == swallowed) { swallowed = -1; return; }
        if (id == edgeId) { edgeUp(x, y); return; }
        if (id == pauseId) { cancelPause(); if (inside(TouchLayout.PAUSE, x, y) && (host == null || !host.pauseOptions())) { release(); input.pulse(TouchInput.PAUSE); } return; }
        if (id == weapon.pointer) {
            int action = weapon.finish(x, y, GameActivity.nativeWeaponState(), weaponSwipe, weaponTap, time);
            if (action != 0) input.pulse(action);
            return;
        }
        if (id == scoresId) { scoresUp(x, y, time); return; }
        if (id == menuId) {
            uiPointer(x, y);
            if (!GameActivity.nativeTouch(0, 0, 0, 0, 0, cursorContext)) syncContext();
            menuId = -1;
            performClick();
            return;
        }
        if (playing) input.up(id, x, y, time);
    }

    /*
     * The engine's pointer screens: the cursor goes under the finger and the left button is down
     * while the finger is (a slider follows a drag); the press reaches the menu once it has seen the
     * cursor there (input.c). The cursor stays inside the screen edges the engine clips it to.
     */
    private boolean uiPointer(float x, float y) {
        float w = pictureWidth(), h = pictureHeight();
        x -= pictureLeft();
        y -= pictureTop();
        if (w <= 0 || h <= 0) return false;
        float insetX = Math.min(w * .5f, 4 * dp), insetY = Math.min(h * .5f, 4 * dp);
        return GameActivity.nativePointer(clamp(x, insetX, w - insetX) / w, clamp(y, insetY, h - insetY) / h, false);
    }
    /** The game's picture: this view, or a narrower one in its middle (PortDisplay.picture). */
    private View picture;
    void setPicture(View view) { picture = view; }
    private boolean hasPicture() { return picture != null && picture.getWidth() > 0 && picture.getHeight() > 0; }
    int pictureLeft() { return hasPicture() ? picture.getLeft() : 0; }
    int pictureTop() { return hasPicture() ? picture.getTop() : 0; }
    int pictureWidth() { return hasPicture() ? picture.getWidth() : getWidth(); }
    int pictureHeight() { return hasPicture() ? picture.getHeight() : getHeight(); }

    private void uiDown(int id, float x, float y) {
        if (menuId >= 0) return;
        GameActivity.nativeMenuCursor(false);
        if (uiPointer(x, y) && GameActivity.nativeTouch(0, 0, 0, 0, TouchInput.FIRE, cursorContext)) menuId = id;
        else syncContext();
    }
    private int uiAction(int control) {
        switch (control) {
        case TouchLayout.UI_PAUSE: return 2;
        case TouchLayout.SCREENSHOT: return 4;
        case TouchLayout.SAY_ALL: return 32;
        case TouchLayout.SAY_TEAM: return 64;
        case TouchLayout.FLASHLIGHT: return 512;
        default: return 0;
        }
    }
    private int direction(int control) {
        switch (control) {
        case TouchLayout.MOVE_FORWARD: return TouchInput.DIR_FORWARD;
        case TouchLayout.MOVE_BACK: return TouchInput.DIR_BACK;
        case TouchLayout.MOVE_LEFT: return TouchInput.DIR_LEFT;
        case TouchLayout.MOVE_RIGHT: return TouchInput.DIR_RIGHT;
        default: return 0;
        }
    }

    private void pauseDown(int id) {
        if (pauseId >= 0) return;
        pauseId = id;
        postDelayed(pauseHold, ViewConfiguration.getLongPressTimeout());
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
    }
    private void cancelPause() { pauseId = -1; removeCallbacks(pauseHold); }

    // ------------------------------------------------- weapon button gestures
    private void weaponDown(int id, float x, float y, long time) {
        if (!weapon.begin(id, x, y, ViewConfiguration.get(getContext()).getScaledTouchSlop(), dp, time)) return;
        if (weaponWheel) {
            weaponState = GameActivity.nativeWeaponState();
            weapon.openWheel(safe.left, safe.top, getWidth() - safe.right, getHeight() - safe.bottom, dp);
            activity.hintOnce("weaponWheelHintSeen",
                "Hold the weapon switch button to open the weapon wheel. Move your finger to switch weapons.",
                "Зажмите кнопку смены оружия, чтобы открыть колесо оружия. Для смены оружия переместите палец.",
                "Halte die Waffenwechseltaste für das Waffenrad. Wische, um die Waffe zu wechseln.", "Maintenez le bouton de changement d’arme pour ouvrir la roue. Glissez le doigt pour changer d’arme.", "Tieni premuto il pulsante del cambio arma per aprire la ruota delle armi. Scorri con il dito per cambiare arma.",
                "Mantén pulsado el botón de cambio de arma para abrir la rueda. Desliza el dedo para cambiar de arma.", "Podržením tlačítka pro změnu zbraně otevřete kruh zbraní. Zbraň vyberete pohybem prstu.", "Przytrzymaj przycisk zmiany broni, aby otworzyć koło broni. Przesuń palec, aby zmienić broń.");
        }
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
    }
    private void drawWeaponPicker(Canvas canvas) {
        float cx = weapon.centerX, cy = weapon.centerY, r = weapon.radius;
        float sweep = 360f / WeaponGesture.SLOT_COUNT;
        int current = ((weaponState >>> 8) & 7) - 1;
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(0xD012161C);
        canvas.drawCircle(cx, cy, r, paint);
        for (int slot = 0; slot < WeaponGesture.SLOT_COUNT; ++slot) {
            if ((weaponState & (1 << slot)) == 0) continue;
            float start = WeaponGesture.sectorStart(slot);
            paint.setColor(slot == weapon.selected ? ACCENT : 0xF63C444E);
            canvas.drawArc(cx - r, cy - r, cx + r, cy + r, start + 1, sweep - 2, true, paint);
            if (slot == current) {
                float rim = Math.min(5 * dp, r * .06f), mid = r - rim / 2;
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(rim);
                paint.setColor(0xFFFFDA9C);
                canvas.drawArc(cx - mid, cy - mid, cx + mid, cy + mid, start + 1, sweep - 2, false, paint);
                paint.setStyle(Paint.Style.FILL);
            }
            double a = Math.toRadians(start + sweep / 2);
            float x = cx + (float)Math.cos(a) * r * .69f, y = cy + (float)Math.sin(a) * r * .69f;
            drawText(canvas, Integer.toString(slot + 1), x, y, Math.min(20 * dp, r * .22f), r * .46f, 0xFFFFFFFF);
        }
        float center = weapon.deadZone();
        paint.setColor(0xFF20242B);
        canvas.drawCircle(cx, cy, center, paint);
        int focus = weapon.selected >= 0 ? weapon.selected : current;
        boolean named = hasWeaponName(focus, weaponState);
        if (named) {
            String[] lines = stockNameLines[focus];
            float textSize = Math.min(16 * dp, center * .43f);
            float middle = weapon.selected >= 0 ? cy : cy - center * .19f;
            for (int i = 0; i < lines.length; ++i) {
                float lineY = middle + (i - (lines.length - 1) * .5f) * textSize;
                drawText(canvas, lines[i], cx, lineY, textSize, center * 1.8f, 0xFFFFFFFF);
            }
        }
        if (weapon.selected < 0) {
            paint.setStrokeWidth(2 * dp);
            paint.setColor(0xFFBCC3CA);
            float cross = center * (named ? .11f : .23f), y = named ? cy + center * .55f : cy;
            canvas.drawLine(cx - cross, y - cross, cx + cross, y + cross, paint);
            canvas.drawLine(cx + cross, y - cross, cx - cross, y + cross, paint);
        } else if (!named) {
            drawText(canvas, Integer.toString(focus + 1), cx, cy, center * .7f, center * 1.8f, 0xFFFFFFFF);
        }
    }
    private boolean hasWeaponName(int slot, int state) {
        return slot >= 0 && slot < stockNames.length && (state & (1 << (20 + slot))) != 0;
    }

    // ----------------------------------------------------------------- scores
    private void scoresDown(int id, float x, float y, long time) {
        if (scoresId >= 0) return;
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
        if (input.latched(TouchInput.SCORES)) { input.toggle(TouchInput.SCORES); swallowed = id; return; }
        if (input.down(id, x, y, TouchInput.SCORES, TouchInput.PASSIVE, time)) { scoresId = id; scoresTime = SystemClock.uptimeMillis(); }
    }
    private void scoresUp(float x, float y, long time) {
        int id = scoresId;
        scoresId = -1;
        // A tap keeps the original results shown: latch before the finger's hold ends.
        if (SystemClock.uptimeMillis() - scoresTime < SCORES_TAP_MS) input.toggle(TouchInput.SCORES);
        input.up(id, x, y, time);
    }

    // ------------------------------------------------------------- back edge
    /** The bottom band of each side edge is kept from the system's back gesture (the stick
     *  and the right thumb live there); an inward swipe that starts in it is Back. */
    private void excludeBackGesture() {
        if (android.os.Build.VERSION.SDK_INT < 29) return;
        int w = getWidth(), h = getHeight();
        if (w < 8 || h < 8) return;
        int edge = backEdgePx(), band = Math.min(h, Math.round(200 * dp)), top = h - band;
        List<Rect> rects = new ArrayList<>();
        // A moved button needs gesture priority at its new height, too.
        for (int c = 0; c < TouchLayout.COUNT; ++c) {
            if (!shown[c]) continue;
            float r = controlR[c] + 4 * dp;
            int y1 = Math.max(0, (int)(controlY[c] - r)), y2 = Math.min(h, (int)Math.ceil(controlY[c] + r));
            if (controlX[c] - r < edge) rects.add(new Rect(0, y1, edge, y2));
            if (controlX[c] + r > w - edge) rects.add(new Rect(w - edge, y1, w, y2));
        }
        rects.add(new Rect(0, top, edge, h));
        rects.add(new Rect(w - edge, top, w, h));
        setSystemGestureExclusionRects(rects);
        if (!excludeLogged) {
            excludeLogged = true;
            android.util.Log.i("painkiller", "back exclude " + rects + " view=" + w + "x" + h);
        }
    }
    private int backEdgePx() {
        int edge = Math.round(24 * dp);
        WindowInsets insets = getRootWindowInsets();
        if (insets != null && android.os.Build.VERSION.SDK_INT >= 29)
            edge = Math.max(edge, Math.max(insets.getSystemGestureInsets().left, insets.getSystemGestureInsets().right));
        int w = getWidth();
        if (w > 8 && edge * 2 >= w) edge = w / 4;
        return Math.max(edge, 1);
    }
    private boolean inBackEdge(float x, float y) {
        if (backAction == null || getWidth() < 8 || y < getHeight() - 200 * dp) return false;
        float edge = backEdgePx();
        return x <= edge || x >= getWidth() - edge;
    }
    /** The top-center compass and counters use the gameplay HUD scale. */
    private boolean resultsHudHit(float x, float y) {
        float h = getHeight();
        return y >= 0 && y <= .13f * h * hudScale && Math.abs(x - getWidth() * .5f) <= .33f * h * hudScale;
    }
    private void edgeUp(float x, float y) {
        edgeId = -1;
        float dx = x - edgeX, dy = y - edgeY;
        boolean inward = edgeX <= getWidth() * .5f ? dx > 48 * dp : dx < -48 * dp;
        if (inward && Math.abs(dx) > Math.abs(dy) * 1.2f && backAction != null) backAction.run();
    }

    // ----------------------------------------------------------------- editor
    private boolean editTouch(MotionEvent event) {
        int action = event.getActionMasked(), index = event.getActionIndex(), id = event.getPointerId(index);
        float x = event.getX(index), y = event.getY(index);
        if (layoutDirty) buildLayout();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (editId >= 0 && pinchId < 0 && editControl >= 0) {
                int first = event.findPointerIndex(editId);
                if (first >= 0) {
                    pinchSpan = (float) Math.hypot(x - event.getX(first), y - event.getY(first));
                    pinchSize = editSize();
                    pinchId = id;
                }
            } else if (editId < 0) {
                int control = hit(x, y);
                if (control >= 0) {
                    editId = id; editControl = control;
                    editDX = controlX[control] - x; editDY = controlY[control] - y;
                    if (host != null) host.refreshLayoutEditor();
                    haptic(HapticFeedbackConstants.VIRTUAL_KEY);
                }
            }
        } else if (action == MotionEvent.ACTION_MOVE) {
            int pointer = editId < 0 ? -1 : event.findPointerIndex(editId);
            int second = pinchId < 0 ? -1 : event.findPointerIndex(pinchId);
            if (pointer >= 0 && second >= 0 && pinchSpan > 1) {
                editSize(pinchSize * (float) Math.hypot(event.getX(second) - event.getX(pointer), event.getY(second) - event.getY(pointer)) / pinchSpan);
                if (host != null) host.refreshLayoutEditor();
            } else if (pointer >= 0) dragTo(editControl, event.getX(pointer) + editDX, event.getY(pointer) + editDY);
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            if (id == pinchId) pinchId = -1;
            if (id == editId) { editId = pinchId = -1; layoutDirty = true; }
        } else if (action == MotionEvent.ACTION_CANCEL) {
            editId = pinchId = -1;
        }
        invalidate();
        return true;
    }
    private void dragTo(int control, float x, float y) {
        if (control < 0) return;
        float nx = clamp(x / Math.max(1, getWidth()), 0, 1), ny = clamp(y / Math.max(1, getHeight()), 0, 1);
        customX[control] = leftHanded && TouchLayout.mirrorsCustomX(control) ? 1 - nx : nx;
        customY[control] = ny;
        layoutDirty = true;
    }

    // ---------------------------------------------------------- accessibility
    private static final int PICK_SLOT_ACTION = 0x7f010100;
    private boolean weaponClick(int control) {
        return (control == TouchLayout.WEAPON && weaponTap != WeaponGesture.TAP_OFF) ||
            control == TouchLayout.PREVIOUS_WEAPON || control == TouchLayout.NEXT_WEAPON ||
            (control >= TouchLayout.WEAPON1 && control <= TouchLayout.WEAPON14);
    }
    private final AccessibilityNodeProvider nodes = new AccessibilityNodeProvider() {
        @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
            if (layoutDirty) buildLayout();
            if (id == HOST_VIEW_ID) {
                AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain(GameControls.this);
                onInitializeAccessibilityNodeInfo(info);
                for (int i = 0; i < TouchLayout.COUNT; i++) if (shown[i]) info.addChild(GameControls.this, i);
                return info;
            }
            if (id < 0 || id >= TouchLayout.COUNT || !shown[id]) return null;
            AccessibilityNodeInfo info = AccessibilityNodeInfo.obtain(GameControls.this, id);
            info.setClassName("android.widget.Button");
            info.setPackageName(getContext().getPackageName());
            info.setSource(GameControls.this, id);
            info.setParent(GameControls.this);
            info.setContentDescription(accessibilityLabel(id));
            info.setClickable(true);
            info.setEnabled(true);
            info.setVisibleToUser(true);
            if (!editing && weaponClick(id)) info.addAction(AccessibilityNodeInfo.ACTION_CLICK);
            if (!editing && id == TouchLayout.WEAPON && weaponWheel) {
                int state = GameActivity.nativeWeaponState();
                for (int slot = 0; slot < WeaponGesture.SLOT_COUNT; ++slot) {
                    if ((state & (1 << slot)) == 0) continue;
                    String name = activity.say("Weapon ", "Оружие ",
                        "Waffe ", "Arme ", "Arma ",
                        "Arma ", "Zbraň ", "Broń ") + (slot + 1);
                    if (hasWeaponName(slot, state)) name += " · " + stockNames[slot];
                    info.addAction(new AccessibilityNodeInfo.AccessibilityAction(PICK_SLOT_ACTION + slot, name));
                }
            }
            Rect local = new Rect(Math.round(controlX[id] - controlR[id]), Math.round(controlY[id] - controlR[id]),
                Math.round(controlX[id] + controlR[id]), Math.round(controlY[id] + controlR[id]));
            info.setBoundsInParent(local);
            int[] origin = new int[2];
            getLocationOnScreen(origin);
            info.setBoundsInScreen(new Rect(local.left + origin[0], local.top + origin[1], local.right + origin[0], local.bottom + origin[1]));
            return info;
        }
        @Override public boolean performAction(int id, int requested, Bundle args) {
            syncContext();
            if (layoutDirty) buildLayout();
            if (editing || !playing || id < 0 || id >= shown.length || !shown[id]) return false;
            int state = GameActivity.nativeWeaponState();
            int command;
            if (requested == AccessibilityNodeInfo.ACTION_CLICK && weaponClick(id)) {
                command = id == TouchLayout.WEAPON ? WeaponGesture.tapAction(weaponTap, state) : action(id);
            } else {
                int slot = requested - PICK_SLOT_ACTION;
                if (id != TouchLayout.WEAPON || !weaponWheel || slot < 0 || slot >= WeaponGesture.SLOT_COUNT ||
                    (state & (1 << slot)) == 0) return false;
                command = TouchInput.WEAPON1 << slot;
            }
            if (command == 0) return false;
            input.pulse(command);
            return true;
        }
    };
    @Override public AccessibilityNodeProvider getAccessibilityNodeProvider() { return nodes; }
}
