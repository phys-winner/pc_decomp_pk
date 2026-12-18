package org.painkiller.port;

import android.content.Context;
import android.hardware.input.InputManager;
import android.util.SparseIntArray;
import android.view.Choreographer;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.View;

/**
 * A real keyboard, mouse and gamepad.
 *
 * The keyboard is the PC keyboard: Win32 virtual keys that the host turns into DirectInput scan
 * codes (the world's KeyboardTick) and into the input system's own window messages (the menus'
 * HandleMessages), so the game's bindings and the key binding page work as on the PC.
 * Arrow keys and Enter can drive the menu cursor when a field isn't accepting input.
 *
 * The mouse is the PC mouse. While the world owns input the pointer is captured and its counts
 * are DirectInput's relative axes (the game's own sensitivity and smoothing apply); on the
 * engine's screens the cursor follows the pointer. Buttons and the wheel are the mouse's own.
 *
 * Painkiller has no gamepad support, so the gamepad gives the game's commands, as the touch
 * layer does (pk_port.c, its own source next to touch): the left stick and the D-pad move, the
 * right stick turns the camera in mouse counts, the triggers fire. On the engine's screens the
 * left stick and the D-pad move the cursor, A clicks, B and Start are Escape. The game's
 * Gamepad page (Port.lua) chooses each button's command; its key binding widget gets the pad's
 * buttons as virtual keys of their own (PAD_KEY + bit index).
 */
final class PhysicalInput implements Choreographer.FrameCallback {
    /** Context modes (pk_port.c). */
    private static final int MODE_NONE = 1, MODE_WORLD = 2, MODE_POINTER = 3;
    /** Camera speed of a fully deflected right stick, degrees per second at the game's default
     *  mouse sensitivity (40); the game's own sensitivity and inversion scale it like a mouse. */
    private static final float LOOK_YAW_DPS = 200f, LOOK_PITCH_DPS = 130f;
    /** DirectInput counts per degree of camera at Cfg.MouseSensitivity 40, a few counts per
     *  frame as the stick sends them: measured with CAM.GetAng() on level C1L1 (308 counts over
     *  a second turned 98.6 degrees). */
    private static final float COUNTS_PER_DEGREE = 3.1f;
    /** Cursor speed of a fully deflected stick on the engine's screens, screen heights per second. */
    private static final float CURSOR_SPEED = 1.1f;
    private static final float STICK_DEAD = .18f, TRIGGER_ON = .45f, TRIGGER_OFF = .30f;

    // Pad buttons (this class's own bits).
    private static final int P_A = 1, P_B = 2, P_X = 4, P_Y = 8, P_LB = 16, P_RB = 32, P_L2 = 64, P_R2 = 128,
        P_SELECT = 256, P_START = 512, P_L3 = 1024, P_R3 = 2048, P_UP = 4096, P_DOWN = 8192, P_LEFT = 16384,
        P_RIGHT = 32768;
    /** Virtual keys without a keyboard meaning; the host names them for the menu (pk_pad_names). */
    private static final int PAD_KEY = 0xC3;
    /** Commands above TouchInput's 32 bits: the directions. */
    private static final int C_FORWARD = 33, C_BACK = 34, C_LEFT = 35, C_RIGHT = 36;

    interface Host {
        /** The activity's own Escape: closes the port's panels first, else the game's Escape. */
        void escape(boolean down);
        /** A port panel (layout editor) takes the mouse as Android views. */
        boolean panelOpen();
        /** The game runs. */
        boolean running();
        void devicesChanged();
        boolean pauseOptions();
    }

    private final Context context;
    private final View view;
    private final Host host;
    private final GameControls controls;
    private final boolean[] keys = new boolean[256];
    private boolean escapeDown;
    private int menuArrows;
    private boolean menuConfirm;
    // Mouse
    private int mouseButtons;
    private boolean captured, mouseSeen;
    // Gamepad
    private int padDevice = -1, padButtons;
    private float lx, ly, rx, ry, lt, rt, hatX, hatY;
    private boolean ticking, padSent;
    private long lastFrameNs;
    private int lastHeld, lastMode;
    private long padContext;
    private boolean skipPadConfirm;
    /** Command of each button: 0 none, TouchInput's bit index + 1, or a direction. Port.lua sends
     *  the player's choice when the game starts and when its page closes. */
    private final int[] padCommands = {3, 4, 5, 7, 6, 7, 2, 1, 9, 8, 0, 5, C_FORWARD, C_BACK, C_LEFT, C_RIGHT};
    private boolean padPage;
    private int padAxes, padCaptured;
    /** Scrolling a menu list: the held D-pad direction, seconds to its repeat, the stick's part of a row. */
    private int scrollHeld;
    private float scrollWait, scrollRest;
    /** A hat direction went to the binding widget: it scrolls again only after its release. */
    private boolean scrollBlocked;
    private final SparseIntArray padKinds = new SparseIntArray();

    private final InputManager.InputDeviceListener devices = new InputManager.InputDeviceListener() {
        @Override public void onInputDeviceAdded(int id) { host.devicesChanged(); }
        @Override public void onInputDeviceRemoved(int id) { deviceGone(id); host.devicesChanged(); }
        @Override public void onInputDeviceChanged(int id) { padKinds.delete(id); host.devicesChanged(); }
    };

    PhysicalInput(Context context, View view, GameControls controls, Host host) {
        this.context = context;
        this.view = view;
        this.controls = controls;
        this.host = host;
        InputManager manager = (InputManager) context.getSystemService(Context.INPUT_SERVICE);
        if (manager != null) manager.registerInputDeviceListener(devices, null);
        view.setOnCapturedPointerListener((v, event) -> captured(event));
    }

    void destroy() {
        InputManager manager = (InputManager) context.getSystemService(Context.INPUT_SERVICE);
        if (manager != null) manager.unregisterInputDeviceListener(devices);
        release();
    }

    private static long gameContext() { return GameActivity.nativeTouchContext(); }
    private static int mode(long context) { return (int) (context & 3); }

    boolean externalControlsAvailable() {
        boolean mouse = false, keyboard = false;
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device == null || device.isVirtual()) continue;
            if (!GameActivity.nativeFalseGamepad(device.getName()) &&
                (device.supportsSource(InputDevice.SOURCE_GAMEPAD) || device.supportsSource(InputDevice.SOURCE_JOYSTICK)))
                return true;
            mouse |= device.supportsSource(InputDevice.SOURCE_MOUSE);
            keyboard |= device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC;
        }
        return mouse && keyboard;
    }

    // =================================================================== keyboard
    static boolean fromGamepad(KeyEvent event) {
        int source = event.getSource();
        if (KeyEvent.isGamepadButton(event.getKeyCode())) return true;
        boolean pad = (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
            || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        if (!pad) return false;
        int code = event.getKeyCode();
        return code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN || code == KeyEvent.KEYCODE_DPAD_LEFT
            || code == KeyEvent.KEYCODE_DPAD_RIGHT || code == KeyEvent.KEYCODE_DPAD_CENTER || code == KeyEvent.KEYCODE_BACK;
    }

    /** Keys Android keeps: volume, media, power, home and the system's Back. */
    private static boolean systemKey(int code) {
        switch (code) {
        case KeyEvent.KEYCODE_VOLUME_UP: case KeyEvent.KEYCODE_VOLUME_DOWN: case KeyEvent.KEYCODE_VOLUME_MUTE:
        case KeyEvent.KEYCODE_MUTE: case KeyEvent.KEYCODE_POWER: case KeyEvent.KEYCODE_HOME:
        case KeyEvent.KEYCODE_APP_SWITCH: case KeyEvent.KEYCODE_ASSIST: case KeyEvent.KEYCODE_VOICE_ASSIST:
        case KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE: case KeyEvent.KEYCODE_MEDIA_PLAY: case KeyEvent.KEYCODE_MEDIA_PAUSE:
        case KeyEvent.KEYCODE_MEDIA_NEXT: case KeyEvent.KEYCODE_MEDIA_PREVIOUS: case KeyEvent.KEYCODE_MEDIA_STOP:
        case KeyEvent.KEYCODE_BRIGHTNESS_UP: case KeyEvent.KEYCODE_BRIGHTNESS_DOWN: case KeyEvent.KEYCODE_SLEEP:
        case KeyEvent.KEYCODE_WAKEUP: case KeyEvent.KEYCODE_CAMERA: case KeyEvent.KEYCODE_SEARCH:
        case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_UNKNOWN:
            return true;
        default:
            return false;
        }
    }

    /** Android key code to a Win32 virtual key (sided modifiers; 0x0C is the host's numpad Enter). */
    static int virtualKey(int code) {
        if (code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z) return 'A' + code - KeyEvent.KEYCODE_A;
        if (code >= KeyEvent.KEYCODE_0 && code <= KeyEvent.KEYCODE_9) return '0' + code - KeyEvent.KEYCODE_0;
        if (code >= KeyEvent.KEYCODE_F1 && code <= KeyEvent.KEYCODE_F12) return 0x70 + code - KeyEvent.KEYCODE_F1;
        if (code >= KeyEvent.KEYCODE_NUMPAD_0 && code <= KeyEvent.KEYCODE_NUMPAD_9) return 0x60 + code - KeyEvent.KEYCODE_NUMPAD_0;
        switch (code) {
        case KeyEvent.KEYCODE_ESCAPE: return 0x1B;
        case KeyEvent.KEYCODE_ENTER: return 0x0D;
        case KeyEvent.KEYCODE_NUMPAD_ENTER: return 0x0C;
        case KeyEvent.KEYCODE_SPACE: return 0x20;
        case KeyEvent.KEYCODE_TAB: return 0x09;
        case KeyEvent.KEYCODE_DEL: return 0x08;
        case KeyEvent.KEYCODE_FORWARD_DEL: return 0x2E;
        case KeyEvent.KEYCODE_INSERT: return 0x2D;
        case KeyEvent.KEYCODE_MOVE_HOME: return 0x24;
        case KeyEvent.KEYCODE_MOVE_END: return 0x23;
        case KeyEvent.KEYCODE_PAGE_UP: return 0x21;
        case KeyEvent.KEYCODE_PAGE_DOWN: return 0x22;
        case KeyEvent.KEYCODE_DPAD_LEFT: return 0x25;
        case KeyEvent.KEYCODE_DPAD_UP: return 0x26;
        case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x27;
        case KeyEvent.KEYCODE_DPAD_DOWN: return 0x28;
        case KeyEvent.KEYCODE_SHIFT_LEFT: return 0xA0;
        case KeyEvent.KEYCODE_SHIFT_RIGHT: return 0xA1;
        case KeyEvent.KEYCODE_CTRL_LEFT: return 0xA2;
        case KeyEvent.KEYCODE_CTRL_RIGHT: return 0xA3;
        case KeyEvent.KEYCODE_ALT_LEFT: return 0xA4;
        case KeyEvent.KEYCODE_ALT_RIGHT: return 0xA5;
        case KeyEvent.KEYCODE_META_LEFT: return 0x5B;
        case KeyEvent.KEYCODE_META_RIGHT: return 0x5C;
        case KeyEvent.KEYCODE_CAPS_LOCK: return 0x14;
        case KeyEvent.KEYCODE_NUM_LOCK: return 0x90;
        case KeyEvent.KEYCODE_SCROLL_LOCK: return 0x91;
        case KeyEvent.KEYCODE_BREAK: return 0x13;
        case KeyEvent.KEYCODE_SYSRQ: return 0x2C;
        case KeyEvent.KEYCODE_GRAVE: return 0xC0;
        case KeyEvent.KEYCODE_MINUS: return 0xBD;
        case KeyEvent.KEYCODE_EQUALS: return 0xBB;
        case KeyEvent.KEYCODE_LEFT_BRACKET: return 0xDB;
        case KeyEvent.KEYCODE_RIGHT_BRACKET: return 0xDD;
        case KeyEvent.KEYCODE_BACKSLASH: return 0xDC;
        case KeyEvent.KEYCODE_SEMICOLON: return 0xBA;
        case KeyEvent.KEYCODE_APOSTROPHE: return 0xDE;
        case KeyEvent.KEYCODE_COMMA: return 0xBC;
        case KeyEvent.KEYCODE_PERIOD: return 0xBE;
        case KeyEvent.KEYCODE_SLASH: return 0xBF;
        case KeyEvent.KEYCODE_NUMPAD_MULTIPLY: return 0x6A;
        case KeyEvent.KEYCODE_NUMPAD_ADD: return 0x6B;
        case KeyEvent.KEYCODE_NUMPAD_SUBTRACT: return 0x6D;
        case KeyEvent.KEYCODE_NUMPAD_DOT: return 0x6E;
        case KeyEvent.KEYCODE_NUMPAD_DIVIDE: return 0x6F;
        default: return 0;
        }
    }

    /**
     * A key event of a real keyboard. Returns false for keys Android keeps and for text the
     * port's text field takes (editorTyping: the game's text field has the IME's focus).
     */
    boolean key(KeyEvent event, boolean editorTyping) {
        int code = event.getKeyCode(), action = event.getAction();
        if (fromGamepad(event)) return padKey(event);
        if (code == KeyEvent.KEYCODE_BACK && (event.getSource() & InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE)
            return true;   // the mouse's back button is not the game's Escape
        if (systemKey(code)) return false;
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return true;
        boolean down = action == KeyEvent.ACTION_DOWN;
        if (editorTyping && !event.isCtrlPressed() && !event.isAltPressed()
            && (event.getUnicodeChar() != 0 || code == KeyEvent.KEYCODE_DEL || code == KeyEvent.KEYCODE_ENTER
                || code == KeyEvent.KEYCODE_NUMPAD_ENTER || code == KeyEvent.KEYCODE_FORWARD_DEL))
            return false;   // typed into the game's text field through the port's editor
        if (code == KeyEvent.KEYCODE_ESCAPE) {
            if (down == escapeDown || (down && event.getRepeatCount() > 0)) return true;
            escapeDown = down;
            host.escape(down);
            return true;
        }
        int vk = virtualKey(code);
        if (vk == 0) return true;
        // A key here would take a gamepad cell and lose its own keyboard binding.
        if (down && padPage && GameActivity.nativeMenuKeyCapture()) return true;
        if (host.panelOpen()) return false;
        if (!keys[vk] && menuKey(vk, down)) return true;
        if (down && event.getRepeatCount() > 0) return true;   // the engine repeats keys itself
        if (!host.running()) return true;
        if (keys[vk] == down) return true;
        keys[vk] = down;
        GameActivity.nativeKey(vk, down);
        return true;
    }

    private boolean menuKey(int vk, boolean down) {
        int arrow = vk >= 0x25 && vk <= 0x28 ? 1 << (vk - 0x25) : 0;
        boolean confirm = vk == 0x0D || vk == 0x0C;
        if (arrow == 0 && !confirm) return false;
        if (!down && ((arrow & menuArrows) != 0 || (confirm && menuConfirm))) {
            menuArrows &= ~arrow;
            if (confirm) setMenuConfirm(false);
            return true;
        }
        if (!down || !host.running() || mode(gameContext()) != MODE_POINTER || GameActivity.nativeMenuKeyCapture())
            return false;
        GameActivity.nativeMenuCursor(true);
        if (confirm) setMenuConfirm(true);
        else {
            menuArrows |= arrow;
            startTicking();
        }
        return true;
    }

    private void setMenuConfirm(boolean held) {
        if (menuConfirm == held) return;
        menuConfirm = held;
        if ((mouseButtons & 1) == 0) GameActivity.nativeMouseButton(0, held);
    }

    // ====================================================================== mouse
    static boolean isMouse(MotionEvent event) {
        if (event.getPointerCount() < 1) return false;
        int tool = event.getToolType(0);
        if (tool == MotionEvent.TOOL_TYPE_MOUSE) return true;
        return event.isFromSource(InputDevice.SOURCE_MOUSE) && tool != MotionEvent.TOOL_TYPE_STYLUS
            && tool != MotionEvent.TOOL_TYPE_FINGER;
    }

    /** A mouse event of the uncaptured pointer (touch or generic dispatch of the activity). */
    boolean mouse(MotionEvent event) {
        if (!host.running()) return false;
        if (host.panelOpen()) { buttons(0); return false; }
        mouseSeen = true;
        GameActivity.nativeMenuCursor(true);
        int action = event.getActionMasked();
        long ctx = gameContext();
        if (mode(ctx) == MODE_WORLD) {
            // The world takes relative counts: capture the pointer and drop this absolute event.
            requestCapture();
            if (action == MotionEvent.ACTION_SCROLL) wheel(event.getAxisValue(MotionEvent.AXIS_VSCROLL));
            buttons(event.getButtonState());
            return true;
        }
        if (action == MotionEvent.ACTION_HOVER_EXIT) return true;
        int w = controls.pictureWidth(), h = controls.pictureHeight();
        if (w > 0 && h > 0) {
            float x = Math.max(0, Math.min(w - 1, event.getX() - controls.pictureLeft()));
            float y = Math.max(0, Math.min(h - 1, event.getY() - controls.pictureTop()));
            GameActivity.nativePointer(x / w, y / h, false);
        }
        if (action == MotionEvent.ACTION_SCROLL) wheel(event.getAxisValue(MotionEvent.AXIS_VSCROLL));
        int state = event.getButtonState();
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) state = 0;
        buttons(state);
        return true;
    }

    /** A captured pointer: relative counts. */
    private boolean captured(MotionEvent event) {
        int action = event.getActionMasked();
        if (mode(gameContext()) != MODE_WORLD || !host.running() || host.panelOpen()) {
            releaseCapture();
            buttons(0);
            return true;
        }
        if (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE
            || action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_UP) {
            float dx = 0, dy = 0;
            for (int i = 0; i < event.getHistorySize(); ++i) { dx += event.getHistoricalX(i); dy += event.getHistoricalY(i); }
            dx += event.getX();
            dy += event.getY();
            if (dx != 0 || dy != 0) GameActivity.nativeMouseMove(dx, dy);
        }
        if (action == MotionEvent.ACTION_SCROLL) wheel(event.getAxisValue(MotionEvent.AXIS_VSCROLL));
        buttons(event.getButtonState());
        return true;
    }

    private void wheel(float v) {
        if (v == 0 || Float.isNaN(v)) return;
        GameActivity.nativeMouseWheel(v);
    }

    /** Android's button state to the game's mouse buttons 0-4 (left, right, middle, back, forward). */
    private void buttons(int state) {
        int now = 0;
        if ((state & (MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_STYLUS_PRIMARY)) != 0) now |= 1;
        if ((state & (MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_STYLUS_SECONDARY)) != 0) now |= 2;
        if ((state & MotionEvent.BUTTON_TERTIARY) != 0) now |= 4;
        if ((state & MotionEvent.BUTTON_BACK) != 0) now |= 8;
        if ((state & MotionEvent.BUTTON_FORWARD) != 0) now |= 16;
        if (padPage) now &= 7;
        int changed = now ^ mouseButtons;
        if (changed == 0) return;
        mouseButtons = now;
        if (menuConfirm) changed &= ~1;
        for (int b = 0; b < 5; ++b) if ((changed & (1 << b)) != 0) GameActivity.nativeMouseButton(b, (now & (1 << b)) != 0);
    }

    private void requestCapture() {
        if (captured || !view.hasWindowFocus()) return;
        if (!view.isFocused()) view.requestFocus();
        view.requestPointerCapture();
        captured = true;
        android.util.Log.i("painkiller", "mouse: pointer captured");
    }

    private void releaseCapture() {
        if (!captured) return;
        captured = false;
        view.releasePointerCapture();
        android.util.Log.i("painkiller", "mouse: pointer released");
    }

    /** The context changed (GameControls polls it): the world captures a mouse that was used. */
    void contextChanged(long context) {
        menuArrows = 0;
        setMenuConfirm(false);
        if (mode(context) == MODE_WORLD) {
            if (mouseSeen && !host.panelOpen()) requestCapture();
        } else {
            releaseCapture();
        }
        if (padContext != 0 && context != padContext) {
            if ((padButtons & P_A) != 0) skipPadConfirm = true;
            padContext = 0;
            lastHeld = 0;
            if (padActive()) startTicking();
        }
    }

    /** The view lost pointer capture (focus, a dialog): the next mouse event asks again. */
    void captureLost() {
        captured = false;
        buttons(0);
    }

    /** The port's own cursor hides: the game draws its cursor on the engine's screens. */
    static void hideSystemPointer(View view) {
        view.setPointerIcon(PointerIcon.getSystemIcon(view.getContext(), PointerIcon.TYPE_NULL));
    }

    // ==================================================================== gamepad
    static boolean isPadMotion(MotionEvent event) {
        return event.isFromSource(InputDevice.SOURCE_JOYSTICK) && event.getActionMasked() == MotionEvent.ACTION_MOVE;
    }

    private static int padBit(int code) {
        switch (code) {
        case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: return P_A;
        case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_BACK: return P_B;
        case KeyEvent.KEYCODE_BUTTON_X: return P_X;
        case KeyEvent.KEYCODE_BUTTON_Y: return P_Y;
        case KeyEvent.KEYCODE_BUTTON_L1: return P_LB;
        case KeyEvent.KEYCODE_BUTTON_R1: return P_RB;
        case KeyEvent.KEYCODE_BUTTON_L2: return P_L2;
        case KeyEvent.KEYCODE_BUTTON_R2: return P_R2;
        case KeyEvent.KEYCODE_BUTTON_SELECT: return P_SELECT;
        case KeyEvent.KEYCODE_BUTTON_START: case KeyEvent.KEYCODE_BUTTON_MODE: return P_START;
        case KeyEvent.KEYCODE_BUTTON_THUMBL: return P_L3;
        case KeyEvent.KEYCODE_BUTTON_THUMBR: return P_R3;
        case KeyEvent.KEYCODE_DPAD_UP: return P_UP;
        case KeyEvent.KEYCODE_DPAD_DOWN: return P_DOWN;
        case KeyEvent.KEYCODE_DPAD_LEFT: return P_LEFT;
        case KeyEvent.KEYCODE_DPAD_RIGHT: return P_RIGHT;
        // Generic HID buttons without a layout: the usual order of A B X Y L R.
        case KeyEvent.KEYCODE_BUTTON_1: return P_A;
        case KeyEvent.KEYCODE_BUTTON_2: return P_B;
        case KeyEvent.KEYCODE_BUTTON_3: return P_X;
        case KeyEvent.KEYCODE_BUTTON_4: return P_Y;
        case KeyEvent.KEYCODE_BUTTON_5: return P_LB;
        case KeyEvent.KEYCODE_BUTTON_6: return P_RB;
        case KeyEvent.KEYCODE_BUTTON_7: return P_L2;
        case KeyEvent.KEYCODE_BUTTON_8: return P_R2;
        case KeyEvent.KEYCODE_BUTTON_9: return P_SELECT;
        case KeyEvent.KEYCODE_BUTTON_10: return P_START;
        default: return 0;
        }
    }

    /** Port.lua: the command of a button. */
    void command(int button, int command) {
        if (button < 0 || button >= padCommands.length || command < 0 || command > C_RIGHT) return;
        padCommands[button] = command;
    }

    /** Port.lua: the game's Gamepad page opened or closed. */
    void padPage(boolean open) { padPage = open; }

    private static void padMenuKey(int bit, boolean down) {
        GameActivity.nativeKey(PAD_KEY + Integer.numberOfTrailingZeros(bit), down);
    }

    /** The triggers and the hat as buttons. */
    private int axisButtons() {
        int b = 0;
        if (lt > ((padAxes & P_L2) != 0 ? TRIGGER_OFF : TRIGGER_ON)) b |= P_L2;
        if (rt > ((padAxes & P_R2) != 0 ? TRIGGER_OFF : TRIGGER_ON)) b |= P_R2;
        if (hatX < -.5f) b |= P_LEFT;
        if (hatX > .5f) b |= P_RIGHT;
        if (hatY < -.5f) b |= P_UP;
        if (hatY > .5f) b |= P_DOWN;
        return b;
    }

    private boolean padKey(KeyEvent event) {
        int bit = padBit(event.getKeyCode());
        if (bit == 0) return true;
        if (host.panelOpen()) return false;
        if (!host.running()) return bit != P_B;   // before the game, B is Back to the launcher
        int action = event.getAction();
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return true;
        padDevice = event.getDeviceId();
        // The binding widget waits for a button; its release belongs to it too.
        if (action == KeyEvent.ACTION_DOWN && padPage && (padButtons & bit) == 0
            && (padCaptured & bit) == 0 && GameActivity.nativeMenuKeyCapture()) {
            padCaptured |= bit;
            padMenuKey(bit, true);
            return true;
        }
        if ((padCaptured & bit) != 0) {
            if (action == KeyEvent.ACTION_UP) { padCaptured &= ~bit; padMenuKey(bit, false); }
            return true;
        }
        int before = padButtons;
        padButtons = action == KeyEvent.ACTION_DOWN ? padButtons | bit : padButtons & ~bit;
        if (before == padButtons) return true;
        // The engine's screens: B and Start are Escape (closing the port's panels first).
        long ctx = gameContext();
        int m = mode(ctx);
        int edge = (padButtons & ~before) | (before & ~padButtons);
        if (m != MODE_WORLD && (edge & (P_B | P_START)) != 0) host.escape((padButtons & edge) != 0);
        if (m == MODE_WORLD && TouchInput.PAUSE == commandBit(padCommands[Integer.numberOfTrailingZeros(bit)])
            && action == KeyEvent.ACTION_DOWN && host.pauseOptions()) return true;
        if (bit == P_A && action == KeyEvent.ACTION_UP) skipPadConfirm = false;
        if (m == MODE_POINTER && bit == P_A && !skipPadConfirm) {
            GameActivity.nativeMenuCursor(true);
            int held = action == KeyEvent.ACTION_DOWN ? TouchInput.FIRE : 0;
            if (GameActivity.nativePad(0, 0, 0, 0, held, ctx)) {
                padContext = ctx;
                lastHeld = held;
            }
        }
        startTicking();
        return true;
    }

    private static float axis(MotionEvent event, InputDevice device, int axis) {
        float v = event.getAxisValue(axis);
        if (Float.isNaN(v)) return 0;
        InputDevice.MotionRange range = device != null ? device.getMotionRange(axis, event.getSource()) : null;
        float flat = range != null ? Math.max(range.getFlat(), STICK_DEAD * .5f) : STICK_DEAD * .5f;
        return Math.abs(v) < flat ? 0 : Math.max(-1, Math.min(1, v));
    }

    /** Which axes carry the right stick and the triggers: Xbox-style RX/RY, LTRIGGER/RTRIGGER, or
     *  generic HID Z/RZ, BRAKE/GAS. Decided per device from its motion ranges. */
    private int kinds(InputDevice device) {
        if (device == null) return 0;
        int id = device.getId(), k = padKinds.get(id, -1);
        if (k >= 0) return k;
        boolean rxry = device.getMotionRange(MotionEvent.AXIS_RX) != null && device.getMotionRange(MotionEvent.AXIS_RY) != null;
        boolean zrz = device.getMotionRange(MotionEvent.AXIS_Z) != null && device.getMotionRange(MotionEvent.AXIS_RZ) != null;
        boolean triggers = device.getMotionRange(MotionEvent.AXIS_LTRIGGER) != null || device.getMotionRange(MotionEvent.AXIS_RTRIGGER) != null;
        boolean pedals = device.getMotionRange(MotionEvent.AXIS_BRAKE) != null || device.getMotionRange(MotionEvent.AXIS_GAS) != null;
        // RX/RY with Z/RZ and no trigger axes: Z/RZ are the triggers (some Linux layouts).
        k = (rxry ? 1 : 0) | (zrz ? 2 : 0) | (triggers ? 4 : 0) | (pedals ? 8 : 0);
        padKinds.put(id, k);
        android.util.Log.i("painkiller", "gamepad " + device.getName() + " axes rx/ry=" + rxry + " z/rz=" + zrz
            + " triggers=" + triggers + " gas/brake=" + pedals);
        return k;
    }

    boolean padMotion(MotionEvent event) {
        if (!host.running() || host.panelOpen()) return false;
        InputDevice device = event.getDevice();
        if (device != null && GameActivity.nativeFalseGamepad(device.getName())) return false;
        padDevice = event.getDeviceId();
        int k = kinds(device);
        lx = axis(event, device, MotionEvent.AXIS_X);
        ly = axis(event, device, MotionEvent.AXIS_Y);
        boolean rxRight = (k & 1) != 0 && ((k & 2) == 0 || (k & 4) != 0 || (k & 8) != 0);
        if (rxRight) { rx = axis(event, device, MotionEvent.AXIS_RX); ry = axis(event, device, MotionEvent.AXIS_RY); }
        else if ((k & 2) != 0) { rx = axis(event, device, MotionEvent.AXIS_Z); ry = axis(event, device, MotionEvent.AXIS_RZ); }
        else rx = ry = 0;
        float left = 0, right = 0;
        if ((k & 4) != 0) {
            left = Math.max(left, event.getAxisValue(MotionEvent.AXIS_LTRIGGER));
            right = Math.max(right, event.getAxisValue(MotionEvent.AXIS_RTRIGGER));
        }
        if ((k & 8) != 0) {
            left = Math.max(left, event.getAxisValue(MotionEvent.AXIS_BRAKE));
            right = Math.max(right, event.getAxisValue(MotionEvent.AXIS_GAS));
        }
        if (rxRight && (k & 2) != 0 && (k & 12) == 0) {
            left = Math.max(left, (event.getAxisValue(MotionEvent.AXIS_Z) + 1) * .5f);
            right = Math.max(right, (event.getAxisValue(MotionEvent.AXIS_RZ) + 1) * .5f);
        }
        lt = Float.isNaN(left) ? 0 : left;
        rt = Float.isNaN(right) ? 0 : right;
        hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X);
        hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
        int axes = axisButtons(), pressed = axes & ~padAxes;
        padAxes = axes;
        if (pressed != 0 && padPage && GameActivity.nativeMenuKeyCapture()) {
            int bit = Integer.lowestOneBit(pressed);
            scrollBlocked = true;
            padMenuKey(bit, true);
            padMenuKey(bit, false);
        }
        if (padActive()) startTicking();
        else if (padSent) startTicking();   // one more frame sends the neutral packet
        return true;
    }

    private boolean padActive() {
        return padButtons != 0 || lx != 0 || ly != 0 || rx != 0 || ry != 0 || lt > TRIGGER_OFF || rt > TRIGGER_OFF
            || Math.abs(hatX) > .5f || Math.abs(hatY) > .5f;
    }

    private void startTicking() {
        if (ticking) return;
        ticking = true;
        Choreographer.getInstance().postFrameCallback(this);
    }

    private static float stick(float v) {
        float a = Math.abs(v);
        if (a <= STICK_DEAD) return 0;
        float n = (a - STICK_DEAD) / (1 - STICK_DEAD);
        return Math.copySign(n * n, v);
    }

    private static int commandBit(int command) {
        return command >= 1 && command <= 32 ? 1 << (command - 1) : 0;
    }

    private void moveMenuCursor(float x, float y, float dt) {
        int w = controls.pictureWidth(), h = controls.pictureHeight();
        if ((x == 0 && y == 0) || w <= 0 || h <= 0) return;
        GameActivity.nativeMenuCursor(true);
        GameActivity.nativePointer(x * CURSOR_SPEED * dt * h / w, y * CURSOR_SPEED * dt, true);
    }

    /** A menu page with a scroll bar: D-pad up and down move its list by rows, the right stick smoothly.
     *  Returns whether the D-pad's vertical directions are taken from the cursor. */
    private boolean scrollMenu(int pressed, float dt) {
        int dir = ((pressed & P_DOWN) != 0 ? 1 : 0) - ((pressed & P_UP) != 0 ? 1 : 0);
        if (dir == 0) scrollBlocked = false;
        if (!GameActivity.nativeListScroll(0)) { scrollHeld = 0; scrollRest = 0; return false; }
        if (scrollBlocked || GameActivity.nativeMenuKeyCapture()) { scrollHeld = 0; scrollRest = 0; return true; }
        int rows = 0;
        if (dir != scrollHeld) { rows = dir; scrollWait = .4f; }
        else if (dir != 0 && (scrollWait -= dt) <= 0) { rows = dir; scrollWait += .08f; }
        scrollHeld = dir;
        float speed = stick(ry);
        scrollRest = speed == 0 ? 0 : scrollRest + speed * 20 * dt;
        int whole = (int) scrollRest;
        scrollRest -= whole;
        if (rows + whole != 0) GameActivity.nativeListScroll(rows + whole);
        return true;
    }

    @Override public void doFrame(long frameNs) {
        ticking = false;
        if (!host.running() || host.panelOpen()) { lastFrameNs = 0; return; }
        float dt = lastFrameNs == 0 ? 1 / 60f : Math.min(.05f, (frameNs - lastFrameNs) / 1e9f);
        lastFrameNs = frameNs;
        long ctx = gameContext();
        int m = mode(ctx);
        boolean active = padActive();
        if (m == MODE_POINTER && menuArrows != 0) {
            float x = ((menuArrows >> 2) & 1) - (menuArrows & 1);
            float y = ((menuArrows >> 3) & 1) - ((menuArrows >> 1) & 1);
            moveMenuCursor(x * .6f, y * .6f, dt);
        }
        float moveX = lx, moveY = -ly;
        padAxes = axisButtons();
        int pressed = padButtons | padAxes;
        if (m == MODE_WORLD) {
            int held = 0;
            if (skipPadConfirm) pressed &= ~P_A;
            for (int i = 0; i < padCommands.length; ++i) {
                if ((pressed & (1 << i)) == 0) continue;
                int command = padCommands[i];
                if (command == C_FORWARD) moveY = 1;
                else if (command == C_BACK) moveY = -1;
                else if (command == C_LEFT) moveX = -1;
                else if (command == C_RIGHT) moveX = 1;
                else held |= commandBit(command);
            }
            float counts = COUNTS_PER_DEGREE * dt;
            float dx = stick(rx) * LOOK_YAW_DPS * counts, dy = stick(ry) * LOOK_PITCH_DPS * counts;
            if (!GameActivity.nativePad(clampUnit(moveX), clampUnit(moveY), dx, dy, held, ctx)) held = 0;
            lastHeld = held;
            padContext = ctx;
            padSent = active;
        } else {
            if (lastMode == MODE_WORLD && (padSent || lastHeld != 0)) {
                // The world's held commands end with the world (the context change already let go natively).
                GameActivity.nativePadReset();
                padSent = false;
                lastHeld = 0;
            }
            if (m == MODE_POINTER) {
                if (scrollMenu(pressed, dt)) pressed &= ~(P_UP | P_DOWN);
                if ((pressed & P_LEFT) != 0) moveX = -1;
                if ((pressed & P_RIGHT) != 0) moveX = 1;
                if ((pressed & P_UP) != 0) moveY = 1;
                if ((pressed & P_DOWN) != 0) moveY = -1;
                float cx = stick(moveX), cy = -stick(moveY);
                if (Math.abs(moveX) == 1 && lx == 0) cx = moveX * .6f;   // D-pad: a steady slower cursor
                if (Math.abs(moveY) == 1 && ly == 0) cy = -moveY * .6f;
                moveMenuCursor(cx, cy, dt);
                int click = (padButtons & P_A) != 0 && !skipPadConfirm ? TouchInput.FIRE : 0;
                if (click != lastHeld) {
                    if (GameActivity.nativePad(0, 0, 0, 0, click, ctx)) lastHeld = click;
                    padSent = click != 0;
                }
                padContext = ctx;
            }
        }
        lastMode = m;
        if (active || padSent || lastHeld != 0 || (m == MODE_POINTER && menuArrows != 0)) startTicking();
        else { lastFrameNs = 0; scrollHeld = 0; }
    }

    private static float clampUnit(float v) { return Math.max(-1, Math.min(1, v)); }

    // ===================================================================== release
    private void deviceGone(int id) {
        padKinds.delete(id);
        if (id == padDevice) padRelease();
        boolean anyMouse = false, anyKeyboard = false;
        for (int other : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(other);
            if (d == null) continue;
            if (d.supportsSource(InputDevice.SOURCE_MOUSE)) anyMouse = true;
            if (d.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC) anyKeyboard = true;
        }
        if (!anyMouse) { releaseCapture(); buttons(0); mouseSeen = false; }
        if (!anyKeyboard) keysUp();
    }

    private void padRelease() {
        for (int held = padCaptured; held != 0; held &= held - 1) padMenuKey(Integer.lowestOneBit(held), false);
        padButtons = padAxes = padCaptured = 0;
        scrollHeld = 0;
        scrollRest = 0;
        scrollBlocked = false;
        lx = ly = rx = ry = lt = rt = hatX = hatY = 0;
        lastHeld = 0;
        padSent = false;
        padContext = 0;
        skipPadConfirm = false;
        GameActivity.nativePadReset();
    }

    private void keysUp() {
        menuArrows = 0;
        setMenuConfirm(false);
        for (int vk = 0; vk < 256; ++vk) if (keys[vk]) { keys[vk] = false; GameActivity.nativeKey(vk, false); }
        if (escapeDown) { escapeDown = false; host.escape(false); }
    }

    /** Focus lost, pause: everything held lets go. */
    void release() {
        keysUp();
        buttons(0);
        padRelease();
        releaseCapture();
    }
}
