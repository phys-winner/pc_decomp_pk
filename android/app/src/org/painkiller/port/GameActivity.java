package org.painkiller.port;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlarmManager;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Display;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputConnectionWrapper;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.List;
import java.util.Locale;
import java.util.Objects;

import org.painkiller.port.launcher.FpsOverlay;
import org.painkiller.port.launcher.Launch;

/** Landscape surface, device-sized picture, and the editable touch layer. The shared launcher
 *  (org.painkiller.port.launcher) starts it with the game folder and the renderer; it hears back
 *  whether the game refused to start, showed its first frame or ended. */
public final class GameActivity extends Activity implements SurfaceHolder.Callback, GameControls.Host {
    private static boolean engineLoaded;
    /** The activity onGameExit reports to (the native exit callback has no instance). */
    private static WeakReference<GameActivity> current = new WeakReference<>(null);

    /** The installed library is marked read-only before it is mapped. */
    static void loadEngine(android.content.Context context) {
        if (engineLoaded) return;
        java.io.File lib = new java.io.File(context.getApplicationInfo().nativeLibraryDir, "libpainkiller.so");
        lib.setReadOnly();
        if (lib.canWrite()) android.util.Log.w("painkiller", "engine still writable " + lib.getAbsolutePath());
        System.load(lib.getAbsolutePath());
        engineLoaded = true;
    }

    static native void nativeSurface(Surface surface);
    static native int nativeStart(String game, String images, String userdata,
                                  android.content.res.AssetManager assets, boolean crashTest, int renderScale,
                                  int logicalW, int logicalH, boolean worldFsr, boolean uiFsr);
    static native void nativePause(boolean paused);
    static native boolean nativePointer(float x, float y, boolean relative);
    static native void nativeKey(int vk, boolean down);
    /** A physical mouse: DirectInput counts, wheel detents, buttons 0-4. */
    static native void nativeMouseMove(float dx, float dy);
    static native void nativeMouseWheel(float detents);
    static native void nativeMouseButton(int button, boolean down);
    /** A physical gamepad: the touch packet of its own source (pk_port.c). */
    static native boolean nativePad(float moveX, float moveY, float lookX, float lookY, int held, long context);
    static native void nativePadReset();
    static native int nativeConfigure(float fps);
    private static native long nativeFrameTimes(int[] intervalsUs);
    /** The port's current settings (key=value lines) for the Android page of the game's options. */
    static native void nativePortValues(String values);
    /** What the page sent since the last call: key=value lines and !commands; null when nothing. */
    static native String nativePortPoll();
    static native int nativeBackAction(boolean settingsOpen, boolean editorOpen, boolean gameStarted);
    static native void nativeDisplayRates(float[] rates, float current);
    static native float nativeResolveCap(float saved, int legacy, float refresh, int[] migrated);
    static native boolean nativeFalseGamepad(String name);
    /** 0 while the world owns input; else the bits of the engine's screens (menu, loading, board...). */
    static native int nativeGameState();
    /** The touch layer's input context: (epoch << 2) | mode, mode 1 nothing, 2 the world, 3 the engine's pointer screens. */
    static native long nativeTouchContext();
    /** Stick (right and forward positive), look in mouse counts, TouchInput's held bits; false: a stale context. */
    static native boolean nativeTouch(float moveX, float moveY, float lookX, float lookY, int held, long context);
    static native void nativeTouchReset();
    static native boolean nativeAutoJump(int mode, int command);
    static native void nativeTouchUiAction(int action, long context);
    static native int nativeWeaponState();
    static native boolean nativeTouchZoomSupported();
    private static native boolean nativeInLevel();
    static native void nativeMenuCursor(boolean visible);
    static native void nativeGyro(float dx, float dy, long context);
    static native int nativeAimState();
    private static native void nativePortSync(boolean touchVisible, float displayHz);
    private static native void nativeControlOptions();
    private static native boolean nativeCheat(int command);
    static native void nativePreviousExit(int reason);
    static native long nativeTextEditorTarget();
    static native boolean nativeMenuKeyCapture();
    /** Scrolls the open menu page's list by rows (down is positive); false without a scroll bar. */
    static native boolean nativeListScroll(int rows);
    static native void nativeText(String text);
    static native void nativeDelete();
    static native void nativeTextEditorClose();
    /** INT_MIN while the game loads, INT_MAX once a frame was presented, else what the game thread returned. */
    static native int nativeStatus();
    /** Why the game's PE images could not be made ("missing" or "mismatch", a tab, Bin/...); null if they were. */
    static native String nativeImageProblem();
    /** The launcher's Vulkan mode whose driver could not start (the renderer then runs OpenGL ES); null if none. */
    /** Lets the native exit (ExitProcess, the CRT's exit) call onGameExit before it ends the process. */
    static native void nativeExitCallback();

    private volatile Launch launch;
    private boolean started;
    /** The game presented a frame; the game thread returned (its engine cannot start again). */
    private boolean frameShown, ended;
    private boolean displayApplied;
    private int width, height;
    private FrameLayout root;
    private FpsOverlay fpsOverlay;
    private String fpsOverlayMode;
    private GameControls controls;
    private PhysicalInput physical;
    private GyroInput gyro;
    private boolean resumed;
    private float displayHz = 60f;
    private boolean externalControls, touchPromptShown;
    private AlertDialog touchPrompt;
    private AlertDialog modal;
    private boolean bloomWarningPending;
    private boolean escapeConsumed;
    private TouchLayoutEditor layoutEditor;
    private View settings;
    private TextView status;
    private EditText editor;
    private boolean editorShown;
    private boolean editorMute;
    private long editorTarget;
    private final Runnable boot = this::startGame;
    /* Randomguy7's Fix Compilation: checked once per start (FixPack); the layer the game reads. */
    private boolean fixesChecked;
    private boolean scriptsPreparing;
    private AlertDialog executableDialog;
    private File preparedExecutableImages;
    private int scriptsGeneration;
    private boolean surfaceReady;
    private boolean modLoader;
    private String fixesChoice = "";
    private boolean fixesFound;
    private File fixesLayer;
    private final Runnable editorPoll = new Runnable() {
        @Override public void run() {
            pollEditor();
            if (controls != null) controls.postDelayed(this, 200);
        }
    };
    private static final String[] UI_LANGUAGES = {"ru", "de", "fr", "it", "es", "cs", "pl"};
    private String launchLanguage = "en";
    private String uiLanguage = "en";

    /** The Android page of the game's options (android/port/Port.lua) answers through the native side. */
    private final Runnable portPoll = new Runnable() {
        @Override public void run() {
            if (started) {
                String reply = nativePortPoll();
                if (reply != null) applyPortReply(reply);
                showBloomWarning();
            }
            if (controls != null) controls.postDelayed(this, 250);
        }
    };
    private final DisplayManager.DisplayListener displays = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int id) { }
        @Override public void onDisplayRemoved(int id) { }
        @Override public void onDisplayChanged(int id) {
            if (displayApplied && getWindowManager().getDefaultDisplay().getDisplayId() == id) applyDisplay();
        }
    };
    /** The launcher learns of the first presented frame (the start counts, this renderer works) and of a
     *  game thread that returned instead of ending the process. */
    private final Runnable statusPoll = new Runnable() {
        @Override public void run() {
            if (!started || ended) return;
            int result = nativeStatus();
            if (result == Integer.MAX_VALUE) {
                if (!frameShown) {
                    frameShown = true;
                    android.util.Log.i("painkiller", "first frame");
                    if (launch != null) launch.firstFrame(root);
                    offerTouchControls();
                }
                if (resumed && nativeInLevel() && prefs().getBoolean("touchVisible", true))
                    hintOnce("scoresHintSeen", "Tap the upper-center HUD to show or hide the level results.",
                        "Коснитесь панели вверху по центру, чтобы показать или скрыть результаты уровня.",
                        "Tippe oben mittig auf das HUD, um die Level-Ergebnisse ein- oder auszublenden.", "Touchez le haut du HUD, au milieu, pour afficher ou masquer les résultats du niveau.", "Tocca la parte superiore centrale dell’HUD per mostrare o nascondere i risultati del livello.",
                        "Toca el centro de la parte superior del HUD para mostrar u ocultar los resultados del nivel.", "Klepnutím doprostřed horní části HUDu zobrazíte nebo skryjete výsledky úrovně.", "Dotknij górnej środkowej części HUD-u, aby pokazać lub ukryć wyniki poziomu.");
            } else if (result != Integer.MIN_VALUE && result != Integer.MAX_VALUE - 1) {
                gameEnded(result);
                return;
            }
            if (controls != null) controls.postDelayed(this, frameShown ? 1000 : 100);
        }
    };
    private AudioFocusRequest audioFocus;
    private Object backCallback;
    private long backDownTime = -1;
    private long backKeyUptime = -1;
    private boolean backConsumed, backToLauncher;
    private final AudioManager.OnAudioFocusChangeListener audioFocusListener = focus -> { };

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        /* Before Launch.attach: recordStart replaces launch-painkiller.properties, and a direct
           start with storage still denied never reaches the migrate hook first. */
        GameLanguage.noteUpgrade(this);
        /* Before native code: the launcher's PORT_* variables (renderer, game folder, version) go
           into the process environment. */
        launch = attachLauncher();
        loadEngine(this);
        current = new WeakReference<>(this);
        nativeExitCallback();
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING);
        if (android.os.Build.VERSION.SDK_INT >= 33) {
            android.window.OnBackInvokedCallback callback = this::back;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
            backCallback = callback;
        }
        requestAudioFocus();
        if (android.os.Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams windowOptions = getWindow().getAttributes();
            windowOptions.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(windowOptions);
        }
        hideSystemUi();
        phoneInterface();
        /* The chosen format of the picture ("aspect" = width * 100 + height, 0 the whole screen). The
           game gets this view's size at its start, so a change applies after a restart. */
        final int aspect = prefs().getInt("aspect", 0);
        SurfaceView surface = new SurfaceView(this) {
            @Override protected void onMeasure(int widthSpec, int heightSpec) {
                int[] size = PortDisplay.picture(MeasureSpec.getSize(widthSpec), MeasureSpec.getSize(heightSpec), aspect);
                setMeasuredDimension(size[0], size[1]);
            }
        };
        surface.getHolder().addCallback(this);
        surface.setFocusable(false);
        controls = new GameControls(this);
        controls.setHost(this);
        controls.setPicture(surface);
        controls.setBackAction(this::backFromEdge);
        gyro = new GyroInput(controls);
        physical = new PhysicalInput(this, controls, controls, new PhysicalInput.Host() {
            @Override public void escape(boolean down) { physicalEscape(down); }
            @Override public boolean panelOpen() { return modal != null || layoutEditor != null || settings != null || controls.isEditing(); }
            @Override public boolean running() { return GameActivity.this.running(); }
            @Override public void devicesChanged() { offerTouchControls(); }
            @Override public boolean pauseOptions() { return GameActivity.this.pauseOptions(); }
        });
        controls.setContextListener(context -> {
            physical.contextChanged(context);
            updateGyro();
        });
        controls.setCaptureLost(physical::captureLost);
        PhysicalInput.hideSystemPointer(controls);
        FrameLayout frame = new FrameLayout(this);
        frame.setBackgroundColor(Color.BLACK);
        if (Build.VERSION.SDK_INT >= 29) {
            frame.setForceDarkAllowed(false);
            surface.setForceDarkAllowed(false);
        }
        /* The SurfaceView punches a hole. An opaque background fills that hole and hides the GL buffer. */
        frame.addView(surface, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
        frame.addView(controls, new FrameLayout.LayoutParams(-1, -1));
        attachEditor(frame);
        attachStatus(frame);
        root = frame;
        setContentView(frame);
        controls.post(editorPoll);
        controls.post(portPoll);
    }

    private Launch attachLauncher() {
        Launch attached = null;
        try {
            attached = Launch.attach(this);
        } catch (RuntimeException noLauncher) {
            android.util.Log.w("painkiller", "launcher: " + noLauncher);
        }
        if (!started) {
            Locale deviceLocale = android.content.res.Resources.getSystem().getConfiguration().getLocales().get(0);
            String choice = attached == null ? "system" : attached.option(GameLanguage.OPTION);
            launchLanguage = GameLanguage.resolve(choice, deviceLocale == null ? "" : deviceLocale.getLanguage());
            setUiLanguage(launchLanguage);
        }
        try {
            android.system.Os.setenv("PORT_LANGUAGE", launchLanguage, true);
        } catch (android.system.ErrnoException e) {
            android.util.Log.w("painkiller", "game language environment", e);
        }
        return attached;
    }

    /** The launcher started this activity again: before the game runs, with this start's choices;
     *  while it runs, the start counts once a frame was shown (the launcher recorded a new start). */
    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (ended) return;
        if (!started) {
            ++scriptsGeneration;
            if (executableDialog != null) { executableDialog.dismiss(); executableDialog = null; }
            preparedExecutableImages = null;
            scriptsPreparing = false;
            fixesChecked = false;
            modLoader = false;
            fixesLayer = null;
            fixesChoice = "";
            setIntent(intent);
            launch = attachLauncher();
            startGame();
        } else if (frameShown) {
            setIntent(intent);
            Launch again = attachLauncher();
            if (again != null) {
                launch = again;
                launch.firstFrame(root);
            }
        }
    }

    /** The native exit (android/host/port_launcher.c) right before the game ends its own process:
     *  the launcher records the exit code and opens again after a clean exit. Any thread. */
    private static void onGameExit(int code) {
        GameActivity activity = current.get();
        android.util.Log.i("painkiller", "game exit " + code);
        if (activity != null && activity.launch != null) {
            activity.launch.exiting(code, null);
            // Script initialization refusals are reported by the host before exit(65).
            // Keep that exit code and return to the launcher with an actionable reason.
            if (code == 65) {
                org.painkiller.port.launcher.ScriptFailure.beforeFirstFrame(activity, activity.launch.distribution());
                activity.launch.failed(activity.say(
                    "Game scripts could not start (code 65). Check that they match the engine version.",
                    "Не удалось запустить скрипты игры (код 65). Проверьте их совместимость с версией движка.",
                    "Spielskripte konnten nicht starten (Code 65). Prüfen Sie die passende Engine-Version.",
                    "Les scripts du jeu n’ont pas pu démarrer (code 65). Vérifiez leur compatibilité avec le moteur.",
                    "Impossibile avviare gli script di gioco (codice 65). Verificarne la compatibilità con il motore.",
                    "No se pudieron iniciar los scripts del juego (código 65). Compruebe su compatibilidad con el motor.",
                    "Herní skripty se nespustily (kód 65). Zkontrolujte kompatibilitu s verzí enginu.",
                    "Nie udało się uruchomić skryptów gry (kod 65). Sprawdź zgodność z wersją silnika."));
                Launch.openLauncher(activity, activity.launch.distribution());
            }
        }
    }

    /** The activity's own messages use the language active for this game session. */
    String say(String english, String... translations) {
        for (int i = 0; i < UI_LANGUAGES.length && i < translations.length; ++i) {
            if (UI_LANGUAGES[i].equals(uiLanguage)) {
                String text = translations[i];
                return text == null || text.isEmpty() ? english : text;
            }
        }
        return english;
    }

    /** A message over the black screen when the game cannot start or has stopped; a tap leads to the launcher. */
    private void attachStatus(FrameLayout frame) {
        status = new TextView(this);
        status.setTextColor(0xFFF8F1E3);
        status.setTextSize(16);
        status.setGravity(Gravity.CENTER);
        status.setBackgroundColor(0xE0101014);
        int pad = dp(24);
        status.setPadding(pad, pad, pad, pad);
        status.setOnClickListener(v -> toLauncher());
        status.setVisibility(View.GONE);
        frame.addView(status, new FrameLayout.LayoutParams(-1, -1));
    }

    private void showStatus(String text) {
        if (status == null) return;
        status.setText(text + "\n\n" + say("Tap to open the launcher.", "Нажмите, чтобы открыть лаунчер.",
            "Tippe, um den Launcher zu öffnen.", "Touchez pour ouvrir le lanceur.", "Tocca per aprire il launcher.",
            "Toca para abrir el lanzador.", "Klepnutím otevřete launcher.", "Dotknij, aby otworzyć launcher."));
        status.setVisibility(View.VISIBLE);
        status.bringToFront();
    }

    /** The renderer id that really runs (for the HUD; any thread). */
    private String runningRenderer() {
        return getIntent().getStringExtra(org.painkiller.port.launcher.Launch.EXTRA_RENDERER);
    }

    /** The selected renderer could not start or lost its GPU device (render/pkr_present.c
     *  pkr_renderer_failed through host/port_launcher.c, on the game's thread). No other renderer or driver
     *  takes over (owner's decision, 24 November 2026): the launcher opens and offers its next renderer, and
     *  this process ends. The native record (`recorded`) carries the time since the first frame the renderer
     *  presented, which the status poll learns later: it is kept, and Launch.rendererFailed, which writes the
     *  record from this side's first frame, runs only when the native one is missing. Any thread. */
    private static void onRendererFailed(String reason, boolean deviceLost, boolean recorded) {
        GameActivity activity = current.get();
        android.util.Log.e("painkiller", "renderer failure (" + (deviceLost ? "GPU device lost" : "did not start") + "): " + reason);
        if (activity == null) return;
        if (!recorded && activity.launch != null) activity.launch.rendererFailed(reason, deviceLost);
        if (activity.launch != null) Launch.openLauncher(activity, activity.launch.distribution());
        activity.finish();
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    /** A start the game refuses before its native code runs: shown here and on the launcher's card. */
    private void refuse(String reason) {
        resetPreparation();
        android.util.Log.w("painkiller", "start refused: " + reason);
        showStatus(reason);
        if (launch != null) launch.failed(reason);
    }

    /** A refusal may be retried by onResume/surfaceChanged; no prepared decision survives it. */
    private void resetPreparation() {
        fixesChecked = false;
        scriptsPreparing = false;
        modLoader = false;
        fixesLayer = null;
        fixesChoice = "";
        fixesFound = false;
        preparedExecutableImages = null;
    }

    /** The game thread returned instead of ending the process: 0 goes back to the launcher; else the
     *  reason stays on screen. Images that could not be made are a refusal: the game files are wrong. */
    private void gameEnded(int code) {
        ended = true;
        if (fpsOverlay != null) fpsOverlay.stop();
        android.util.Log.i("painkiller", "game thread returned " + code);
        if (code == 0) {
            if (launch != null) launch.exited(0);
            else finish();
            return;
        }
        String problem = frameShown ? null : nativeImageProblem();
        if (problem != null && problem.indexOf('\t') > 0) {
            String file = problem.substring(problem.indexOf('\t') + 1);
            String reason = problem.startsWith("mismatch")
                ? String.format(say("%s is not the file of Painkiller Black Edition 1.64 (GOG) this port is built for. "
                    + "Other versions of the game are not supported. For a mod, copy only its Data folder over the game and keep the game's own Bin folder.",
                    "%s — не тот файл Painkiller Black Edition 1.64 (GOG), для которой собран порт. "
                    + "Другие версии игры не поддерживаются. Для мода скопируйте поверх игры только его папку Data, сохранив родную папку Bin игры.",
                    "%s gehört nicht zu Painkiller Black Edition 1.64 (GOG). Der Port unterstützt nur diese Spielversion. Kopieren Sie bei einer Mod nur deren Data-Ordner über die Spieldateien und behalten Sie den ursprünglichen Bin-Ordner des Spiels.",
                    "%s ne provient pas de Painkiller Black Edition 1.64 (GOG). Le port prend uniquement en charge cette version du jeu. Pour un mod, copiez uniquement son dossier Data par-dessus celui du jeu et conservez le dossier Bin d’origine du jeu.",
                    "%s non appartiene a Painkiller Black Edition 1.64 (GOG). Il port supporta solo questa versione del gioco. Per una mod, copiare solo la sua cartella Data sopra quella del gioco e mantenere la cartella Bin originale del gioco.",
                    "%s no pertenece a Painkiller Black Edition 1.64 (GOG). El port solo admite esta versión del juego. Para instalar un mod, copia solo su carpeta Data sobre la del juego y conserva la carpeta Bin original del juego.",
                    "Soubor %s nepatří k Painkiller Black Edition 1.64 (GOG). Port podporuje pouze tuto verzi hry. Při instalaci modu zkopírujte přes soubory hry pouze jeho složku Data a ponechte původní složku Bin hry.",
                    "Plik %s nie pochodzi z Painkiller Black Edition 1.64 (GOG). Port obsługuje tylko tę wersję gry. Instalując mod, skopiuj tylko jego folder Data do folderu gry i zachowaj oryginalny folder Bin gry."), file)
                : String.format(say("The game files lack %s.", "В файлах игры нет %s.",
                    "In den Spieldateien fehlt %s.", "Il manque %s dans les fichiers du jeu.", "Manca %s nei file di gioco.",
                    "Falta %s en los archivos del juego.", "V souborech hry chybí %s.", "W plikach gry brakuje %s."), file);
            showStatus(reason);
            if (launch != null) launch.failed(reason);
            return;
        }
        if (launch != null) launch.exited(code);
        showStatus(String.format(Locale.ROOT, say("The game stopped: code %d. Log: %s/painkiller.log",
            "Игра остановилась: код %d. Журнал: %s/painkiller.log",
            "Das Spiel wurde beendet: Code %d. Protokoll: %s/painkiller.log", "Le jeu s’est arrêté : code %d. Journal : %s/painkiller.log", "Il gioco si è arrestato: codice %d. Log: %s/painkiller.log",
            "El juego se ha detenido: código %d. Registro: %s/painkiller.log", "Hra se zastavila: kód %d. Protokol: %s/painkiller.log", "Gra została zatrzymana: kod %d. Dziennik: %s/painkiller.log"), code, userdataDir()));
    }

    /** The launcher, which shows this game (and why it did not start, when it did not). An engine
     *  whose thread ended cannot start again in this process, so the process ends too. */
    private void toLauncher() {
        if (launch != null) Launch.openLauncher(this, launch.distribution());
        finish();
        if (ended) android.os.Process.killProcess(android.os.Process.myPid());
    }

    /** The port settings' "Launcher": the game ends (unsaved progress with it) and the launcher opens. */
    private void quitToLauncher() {
        new android.app.AlertDialog.Builder(this)
            .setMessage(say("Quit the game and open the launcher? Unsaved progress will be lost.",
                "Выйти из игры в лаунчер? Несохранённый прогресс будет потерян.",
                "Spiel beenden und Launcher öffnen? Ungespeicherter Fortschritt geht verloren.", "Quitter le jeu et ouvrir le lanceur ? La progression non sauvegardée sera perdue.", "Uscire dal gioco e aprire il launcher? I progressi non salvati andranno persi.",
                "¿Salir del juego y abrir el lanzador? Se perderá el progreso sin guardar.", "Ukončit hru a otevřít launcher? Neuložený postup se ztratí.", "Zakończyć grę i otworzyć launcher? Niezapisane postępy przepadną."))
            .setPositiveButton(say("Quit", "Выйти",
                "Beenden", "Quitter", "Esci",
                "Salir", "Ukončit", "Wyjdź"), (dialog, which) -> {
                android.util.Log.i("painkiller", "quit to launcher");
                if (launch != null) launch.exited(0);
                else toLauncher();
            })
            .setNegativeButton(say("Cancel", "Отмена",
                "Abbrechen", "Annuler", "Annulla",
                "Cancelar", "Zrušit", "Anuluj"), null)
            .show();
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (!hasFocus && physical != null) physical.release();
        if (hasFocus) hideSystemUi();
        updateGyro();
    }

    private void hideSystemUi() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN |
            View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN |
            View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            if (decor.getWindowInsetsController() != null) {
                decor.getWindowInsetsController().setSystemBarsBehavior(
                    android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                decor.getWindowInsetsController().hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
            }
        }
    }

    /** A phone starts at 150% once, the same rule UT3 uses, until the player picks a scale. */
    private void phoneInterface() {
        SharedPreferences prefs = prefs();
        if (prefs.getBoolean("uiDefaultApplied", false)) return;
        SharedPreferences.Editor editor = prefs.edit().putBoolean("uiDefaultApplied", true);
        if (!prefs.contains("uiPercent")) {
            android.util.DisplayMetrics metrics = new android.util.DisplayMetrics();
            getWindowManager().getDefaultDisplay().getRealMetrics(metrics);
            boolean known = metrics.xdpi > 50 && metrics.ydpi > 50;
            double inches = known ? Math.hypot(metrics.widthPixels / metrics.xdpi, metrics.heightPixels / metrics.ydpi) : 0;
            boolean phone = known ? inches < 7.0 : getResources().getConfiguration().smallestScreenWidthDp < 600;
            if (phone) editor.putInt("uiPercent", 150);
        }
        editor.commit();
    }

    private SharedPreferences prefs() { return getSharedPreferences("port", MODE_PRIVATE); }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        surfaceReady = true;
        nativeSurface(holder.getSurface());
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
        surfaceReady = true;
        width = w;
        height = h;
        nativeSurface(holder.getSurface());
        controls.removeCallbacks(boot);
        controls.postDelayed(boot, 200);
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceReady = false;
        controls.removeCallbacks(boot);
        nativeSurface(null);
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        DisplayManager manager = (DisplayManager) getSystemService(DISPLAY_SERVICE);
        if (manager != null) manager.registerDisplayListener(displays, null);
        if (displayApplied) applyDisplay();
        requestAudioFocus();
        nativePause(false);
        if (!ended) {
            String mode = Launch.option(this, "fps_counter");
            if (!Objects.equals(mode, fpsOverlayMode)) {
                if (fpsOverlay != null) root.removeView(fpsOverlay);
                fpsOverlayMode = mode;
                /* The renderer row names what really runs: OpenGL ES after a Vulkan driver failed to start. */
                fpsOverlay = FpsOverlay.create(this, mode, GameActivity::nativeFrameTimes, this::runningRenderer, () -> 0, null);
                if (fpsOverlay != null) root.addView(fpsOverlay, 1, new FrameLayout.LayoutParams(-1, -1));
            }
            if (fpsOverlay != null) fpsOverlay.start();
        }
        hideSystemUi();
        updateGyro();
        offerTouchControls();
        /* Back from the system settings (access to files) or another app: a refused start is checked again. */
        if (!started && !ended && controls != null && status != null && status.getVisibility() == View.VISIBLE) {
            controls.removeCallbacks(boot);
            controls.postDelayed(boot, 200);
        }
    }

    @Override protected void onPause() {
        android.util.Log.i("painkiller", "pause");
        resumed = false;
        DisplayManager manager = (DisplayManager) getSystemService(DISPLAY_SERVICE);
        if (manager != null) manager.unregisterDisplayListener(displays);
        updateGyro();
        if (fpsOverlay != null) fpsOverlay.stop();
        if (controls != null) controls.release();
        if (physical != null) physical.release();
        nativePause(true);
        abandonAudioFocus();
        super.onPause();
    }

    @Override protected void onUserLeaveHint() {
        android.util.Log.i("painkiller", "user leave");
        super.onUserLeaveHint();
    }

    @Override protected void onDestroy() {
        ended = true;
        ++scriptsGeneration;
        if (executableDialog != null) { executableDialog.dismiss(); executableDialog = null; }
        if (controls != null) controls.removeCallbacks(boot);
        if (current.get() == this) current = new WeakReference<>(null);
        if (physical != null) physical.destroy();
        abandonAudioFocus();
        if (backCallback != null && android.os.Build.VERSION.SDK_INT >= 33)
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(
                (android.window.OnBackInvokedCallback) backCallback);
        super.onDestroy();
    }

    private void updateGyro() {
        if (controls != null) controls.autoJumpMode(clamp(prefs().getInt("autoJump", 0), 0, 2));
        if (gyro == null) return;
        SharedPreferences p = prefs();
        boolean play = resumed && running() && hasWindowFocus() && modal == null && layoutEditor == null &&
            (nativeTouchContext() & 3) == 2;
        gyro.update(play, clamp(p.getInt("gyroMode", 0), 0, 4), clamp(p.getInt("gyroPct", 100), 10, 300));
    }

    void hintOnce(String key, String english, String... translations) {
        if (prefs().getBoolean(key, false)) return;
        prefs().edit().putBoolean(key, true).apply();
        Toast.makeText(this, say(english, translations), Toast.LENGTH_LONG).show();
    }

    private void showBloomWarning() {
        if (!bloomWarningPending || !resumed || ended || modal != null) return;
        bloomWarningPending = false;
        if (prefs().getBoolean("bloomWarningSeen", false)) return;
        prefs().edit().putBoolean("bloomWarningSeen", true).apply();
        showModal(new AlertDialog.Builder(this)
            .setTitle(say("Bloom", "Ореол",
                "Bloom", "Halo lumineux", "Bloom",
                "Resplandor", "Záře", "Poświata"))
            .setMessage(say("Enabling Bloom causes graphical artifacts.",
                "Включение настройки «Ореол» приводит к графическим артефактам.",
                "Aktivierter Bloom verursacht Grafikfehler.", "L’effet de halo provoque des défauts d’affichage.", "L’attivazione del Bloom causa artefatti grafici.",
                "Activar el resplandor causa defectos gráficos.", "Zapnutí záře způsobuje chyby v obrazu.", "Włączenie poświaty powoduje błędy graficzne."))
            .setPositiveButton(say("OK", "Понятно",
                "OK", "OK", "OK",
                "Aceptar", "OK", "OK"), null));
    }

    private void offerTouchControls() {
        if (physical == null || !resumed || !frameShown || ended) return;
        boolean connected = physical.externalControlsAvailable();
        if (connected != externalControls) {
            externalControls = connected;
            touchPromptShown = false;
            if (touchPrompt != null) touchPrompt.dismiss();
        }
        boolean visible = prefs().getBoolean("touchVisible", true);
        if (visible != connected) { touchPromptShown = false; return; }
        if (touchPromptShown || modal != null || layoutEditor != null || editorShown) return;
        touchPromptShown = true;
        touchPrompt = showModal(new AlertDialog.Builder(this)
            .setTitle(say("Touch controls", "Сенсорное управление",
                "Touch-Steuerung", "Commandes tactiles", "Comandi touch",
                "Controles táctiles", "Dotykové ovládání", "Sterowanie dotykowe"))
            .setMessage(connected
                ? say("A gamepad or a keyboard and mouse is connected. Hide the on-screen controls?",
                    "Подключён геймпад или клавиатура с мышью. Скрыть экранные кнопки?",
                    "Ein Gamepad oder Tastatur und Maus sind verbunden. Bildschirmsteuerung ausblenden?", "Une manette ou un clavier et une souris sont connectés. Masquer les commandes à l’écran ?", "È connesso un gamepad oppure una tastiera con mouse. Nascondere i comandi su schermo?",
                    "Hay un mando o un teclado y ratón conectados. ¿Ocultar los controles en pantalla?", "Je připojen gamepad nebo klávesnice a myš. Skrýt ovládání na obrazovce?", "Podłączono pad lub klawiaturę i mysz. Ukryć sterowanie ekranowe?")
                : say("No gamepad or keyboard and mouse is connected. Show the on-screen controls?",
                    "Геймпад и комплект из клавиатуры и мыши не обнаружены. Показать экранные кнопки?",
                    "Kein Gamepad und keine Tastatur mit Maus verbunden. Bildschirmsteuerung anzeigen?", "Aucune manette ni aucun ensemble clavier-souris connecté. Afficher les commandes à l’écran ?", "Non è connesso un gamepad né una tastiera con mouse. Mostrare i comandi su schermo?",
                    "No hay un mando ni un teclado con ratón conectados. ¿Mostrar los controles en pantalla?", "Není připojen gamepad ani klávesnice s myší. Zobrazit ovládání na obrazovce?", "Nie podłączono pada ani klawiatury z myszą. Pokazać sterowanie ekranowe?"))
            .setNegativeButton(say("Keep as is", "Оставить",
                "Beibehalten", "Garder tel quel", "Lascia com’è",
                "Dejar igual", "Ponechat", "Bez zmian"), null)
            .setPositiveButton(connected ? say("Hide", "Скрыть",
                "Ausblenden", "Masquer", "Nascondi",
                "Ocultar", "Skrýt", "Ukryj") : say("Show", "Показать",
                "Anzeigen", "Afficher", "Mostra",
                "Mostrar", "Zobrazit", "Pokaż"), (dialog, which) -> {
                if (connected != physical.externalControlsAvailable()) return;
                prefs().edit().putBoolean("touchVisible", !connected).apply();
                controls.reloadSettings();
                nativePortSync(!connected, displayHz);
            }));
    }

    private AlertDialog showModal(AlertDialog.Builder builder) {
        AlertDialog dialog = builder.create();
        modal = dialog;
        controls.release();
        physical.release();
        updateGyro();
        nativePause(true);
        dialog.setOnDismissListener(ignored -> {
            if (touchPrompt == dialog) touchPrompt = null;
            if (modal != dialog) return;
            modal = null;
            if (resumed) nativePause(false);
            hideSystemUi();
            updateGyro();
            controls.post(this::offerTouchControls);
        });
        dialog.show();
        return dialog;
    }

    @Override public boolean pauseOptions() {
        if (!running() || !nativeInLevel() || !prefs().getBoolean("cheats", false)) return false;
        if (modal != null) return true;
        String[] choices = {say("Control settings", "Настройки управления",
            "Steuerungseinstellungen", "Réglages des commandes", "Impostazioni comandi",
            "Ajustes de control", "Nastavení ovládání", "Ustawienia sterowania"), say("Cheats", "Читы",
            "Cheats", "Triche", "Trucchi",
            "Trucos", "Cheaty", "Kody"),
            say("Game menu", "Меню игры",
                "Spielmenü", "Menu du jeu", "Menu di gioco",
                "Menú del juego", "Herní nabídka", "Menu gry")};
        showModal(new AlertDialog.Builder(this)
            .setTitle(say("Pause", "Пауза",
                "Pause", "Pause", "Pausa",
                "Pausa", "Pauza", "Pauza"))
            .setItems(choices, (dialog, choice) -> controls.post(() -> {
                if (choice == 0) {
                    nativeControlOptions();
                    back();
                }
                else if (choice == 1) showCheats();
                else back();
            }))
            .setNegativeButton(say("Resume", "Продолжить",
                "Fortsetzen", "Reprendre", "Riprendi",
                "Continuar", "Pokračovat", "Wznów"), null));
        return true;
    }

    private void showCheats() {
        String[] commands = {
            say("Full ammo", "Полный боезапас",
                "Volle Munition", "Munitions au maximum", "Munizioni al massimo",
                "Munición al máximo", "Plná munice", "Pełna amunicja"), say("All weapons", "Всё оружие",
                "Alle Waffen", "Toutes les armes", "Tutte le armi",
                "Todas las armas", "Všechny zbraně", "Wszystkie bronie"),
            say("Restore health and armour", "Восстановить здоровье и броню",
                "Gesundheit und Rüstung auffüllen", "Rétablir la santé et l’armure", "Ripristina salute e armatura",
                "Restaurar salud y armadura", "Doplnit zdraví a zbroj", "Przywróć zdrowie i pancerz"),
            say("Health, armour and ammo", "Здоровье, броня и боезапас",
                "Gesundheit, Rüstung und Munition", "Santé, armure et munitions", "Salute, armatura e munizioni",
                "Salud, armadura y munición", "Zdraví, zbroj a munice", "Zdrowie, pancerz i amunicja"), say("Invulnerability", "Неуязвимость",
                "Unverwundbarkeit", "Invulnérabilité", "Invulnerabilità",
                "Invulnerabilidad", "Nezranitelnost", "Nietykalność"),
            say("Always gib enemies", "Разрывать врагов на части",
                "Gegner immer zerfetzen", "Déchiqueter tous les ennemis", "Fai sempre a pezzi i nemici",
                "Despedazar siempre a los enemigos", "Vždy roztrhat nepřátele", "Zawsze rozrywaj wrogów"), say("Weaken enemies", "Ослабить врагов",
                "Gegner schwächen", "Affaiblir les ennemis", "Indebolisci i nemici",
                "Debilitar a los enemigos", "Oslabit nepřátele", "Osłab wrogów"),
            say("99,999 gold", "99 999 золота",
                "99.999 Gold", "99 999 pièces d’or", "99.999 oro",
                "99 999 de oro", "99 999 zlata", "99 999 złota"), say("Haste", "Ускорение",
                "Eile", "Vitesse accrue", "Velocità aumentata",
                "Velocidad aumentada", "Zrychlení", "Przyspieszenie"), say("Demon morph", "Превращение в демона",
                "Dämonenverwandlung", "Transformation en démon", "Trasformazione in demone",
                "Transformación en demonio", "Proměna v démona", "Przemiana w demona"),
            say("Weapon modifier", "Модификатор оружия",
                "Waffenmodifikator", "Modificateur d’armes", "Modificatore armi",
                "Modificador de armas", "Modifikátor zbraní", "Modyfikator broni"), say("Keep bodies", "Сохранять тела",
                "Leichen behalten", "Garder les corps", "Mantieni i cadaveri",
                "Conservar los cadáveres", "Ponechat těla", "Zachowaj ciała"),
            say("Keep decals", "Сохранять следы попаданий",
                "Trefferspuren behalten", "Garder les traces d’impact", "Mantieni i segni dei colpi",
                "Conservar las marcas de impacto", "Ponechat stopy zásahů", "Zachowaj ślady trafień")
        };
        showModal(new AlertDialog.Builder(this)
            .setTitle(say("Cheats", "Читы",
                "Cheats", "Triche", "Trucchi",
                "Trucos", "Cheaty", "Kody"))
            .setItems(commands, (dialog, command) -> {
                if (!nativeCheat(command)) Toast.makeText(this,
                    say("Cheats are available on the first two difficulties in single-player.",
                        "Читы доступны на первых двух сложностях одиночной игры.",
                        "Cheats sind im Einzelspieler auf den ersten beiden Schwierigkeitsgraden verfügbar.", "Les codes de triche sont disponibles en solo dans les deux premières difficultés.", "I trucchi sono disponibili nei primi due livelli di difficoltà in giocatore singolo.",
                        "Los trucos están disponibles en las dos primeras dificultades de un jugador.", "Cheaty jsou dostupné ve hře pro jednoho hráče na prvních dvou obtížnostech.", "Kody działają w grze jednoosobowej na dwóch najniższych poziomach trudności."), Toast.LENGTH_LONG).show();
            })
            .setNegativeButton(say("Close", "Закрыть",
                "Schließen", "Fermer", "Chiudi",
                "Cerrar", "Zavřít", "Zamknij"), null));
    }

    /** Back closes the port panels. Otherwise it is the game's Escape, including a movie skip. */
    @Override public void onBackPressed() {
        android.util.Log.i("painkiller", "back pressed");
        if (backDownTime >= 0) return;
        back();
    }

    /** Edge swipe the system did not turn into a key. */
    private void backFromEdge() {
        long now = android.os.SystemClock.uptimeMillis();
        if (backKeyUptime >= 0 && now - backKeyUptime < 500) return;
        android.util.Log.i("painkiller", "back edge");
        back();
    }

    /** The game takes Back as Escape while it runs; before it started (or after it ended) Back leads to the launcher. */
    private boolean running() { return started && !ended; }

    private void back() {
        int action = nativeBackAction(settings != null, controls != null && controls.isEditing(), running());
        if (action == 1) { dismissSettings(); android.util.Log.i("painkiller", "back closed settings"); return; }
        if (action == 2) { controls.handleBack(); android.util.Log.i("painkiller", "back closed editor"); return; }
        if (action == 3) {
            android.util.Log.i("painkiller", "back escape");
            nativeKey(27, true);
            nativeKey(27, false);
            return;
        }
        android.util.Log.i("painkiller", "back before start: launcher");
        toLauncher();
    }

    /** Escape of a real keyboard or B/Start of a pad: closes the port's panels first, else the
     *  game's Escape (a menu, a movie skip). Never leaves for the launcher. */
    private void physicalEscape(boolean down) {
        if (down) {
            int decision = nativeBackAction(settings != null, controls != null && controls.isEditing(), running());
            escapeConsumed = decision != 3;
            if (decision == 1) dismissSettings();
            else if (decision == 2 && controls != null) controls.handleBack();
            else if (decision == 3) nativeKey(27, true);
            return;
        }
        if (!escapeConsumed && running()) nativeKey(27, false);
        escapeConsumed = false;
    }

    private boolean editorTyping() { return editorShown && editor != null && editor.hasFocus(); }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        if (physical != null && PhysicalInput.isMouse(event) && physical.mouse(event)) return true;
        if (event.getActionMasked() == MotionEvent.ACTION_DOWN && event.isFromSource(InputDevice.SOURCE_TOUCHSCREEN))
            nativeMenuCursor(false);
        if (editorShown && event.getActionMasked() == MotionEvent.ACTION_UP)
            editor.postDelayed(this::showEditorKeyboard, 100);
        return super.dispatchTouchEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (physical != null) {
            if (PhysicalInput.isPadMotion(event) && physical.padMotion(event)) return true;
            if (PhysicalInput.isMouse(event) && physical.mouse(event)) return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        boolean systemBack = event.getKeyCode() == KeyEvent.KEYCODE_BACK && !PhysicalInput.fromGamepad(event)
            && (event.getSource() & InputDevice.SOURCE_MOUSE) != InputDevice.SOURCE_MOUSE;
        if (!systemBack) {
            if (physical != null && physical.key(event, editorTyping())) return true;
            return super.dispatchKeyEvent(event);
        }
        int action = event.getAction();
        if (action == KeyEvent.ACTION_DOWN) {
            if (backDownTime != event.getDownTime()) {
                backDownTime = event.getDownTime();
                backKeyUptime = android.os.SystemClock.uptimeMillis();
                android.util.Log.i("painkiller", "back key");
                int decision = nativeBackAction(settings != null, controls != null && controls.isEditing(), running());
                backConsumed = decision != 3;
                backToLauncher = decision == 0;
                if (decision == 1) dismissSettings();
                else if (decision == 2 && controls != null) controls.handleBack();
            }
            if (!backConsumed && running()) nativeKey(27, true);
            return true;
        }
        if (action == KeyEvent.ACTION_UP && backDownTime == event.getDownTime()) {
            if (!backConsumed && running()) nativeKey(27, false);
            boolean leave = backToLauncher && !event.isCanceled();
            backDownTime = -1;
            backConsumed = false;
            backToLauncher = false;
            if (leave) {
                android.util.Log.i("painkiller", "back key before start: launcher");
                toLauncher();
            }
            return true;
        }
        return true;
    }

    private void requestAudioFocus() {
        AudioManager audio = (AudioManager) getSystemService(AUDIO_SERVICE);
        if (audio == null || audioFocus != null) return;
        AudioAttributes attributes = new AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_GAME)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
            .build();
        audioFocus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(attributes)
            .setOnAudioFocusChangeListener(audioFocusListener)
            .build();
        int result = audio.requestAudioFocus(audioFocus);
        android.util.Log.i("painkiller", "audio focus " + result);
    }

    private void abandonAudioFocus() {
        if (audioFocus == null) return;
        AudioManager audio = (AudioManager) getSystemService(AUDIO_SERVICE);
        if (audio != null) audio.abandonAudioFocusRequest(audioFocus);
        audioFocus = null;
    }

    private void startGame() {
        if (scriptsPreparing || executableDialog != null || started || ended || isFinishing() || isDestroyed() || current.get() != this
            || !surfaceReady || width < 8 || height < 8 || width < height) return;
        /* The launcher asks for access to all files and checks the game files before Play; a start
           from elsewhere (a tool, a stale task) is still refused here, in the launcher's words. */
        File game = gameFolder();
        final String selectedMod = selectedModId();
        final File mod = org.painkiller.port.launcher.Mods.folder(this, selectedMod);
        if (selectedMod != null && (!org.painkiller.port.launcher.Mods.validId(selectedMod)
            || mod == null || !mod.isDirectory() || Files.isSymbolicLink(mod.toPath()) || !new File(mod, "mod.json").isFile())) {
            refuse(org.painkiller.port.launcher.Mods.missingMessage(this));
            return;
        }
        if (!storageGranted()) {
            refuse(String.format(say("Painkiller needs access to all files to read %s. Allow it in the launcher.",
                "Painkiller нужен доступ ко всем файлам, чтобы читать %s. Разрешите его в лаунчере.",
                "Painkiller braucht Zugriff auf alle Dateien, um %s zu lesen. Erlaube den Zugriff im Launcher.", "Painkiller doit accéder à tous les fichiers pour lire %s. Autorisez-le dans le lanceur.", "Painkiller richiede l’accesso a tutti i file per leggere %s. Concedilo nel launcher.",
                "Painkiller necesita acceso a todos los archivos para leer %s. Concédelo en el lanzador.", "Painkiller potřebuje přístup ke všem souborům, aby mohl číst %s. Povolte jej v launcheru.", "Painkiller potrzebuje dostępu do wszystkich plików, aby odczytać %s. Zezwól w launcherze."), game));
            return;
        }
        String mounted = android.system.Os.getenv("PORT_MOUNT_GAME");
        if ((mounted == null || mounted.isEmpty()) && (!exists(game, "Bin/Painkiller.exe") || !exists(game, "Data"))) {
            refuse(String.format(say("Painkiller files not found in %s. Choose the game folder in the launcher.",
                "Файлы Painkiller не найдены в %s. Выберите папку игры в лаунчере.",
                "Keine Painkiller-Dateien in %s gefunden. Wähle den Spielordner im Launcher.", "Fichiers de Painkiller introuvables dans %s. Choisissez le dossier du jeu dans le lanceur.", "File di Painkiller non trovati in %s. Scegli la cartella del gioco nel launcher.",
                "No se han encontrado los archivos de Painkiller en %s. Elige la carpeta del juego en el lanzador.", "Soubory Painkilleru nebyly v %s nalezeny. Vyberte složku hry v launcheru.", "Nie znaleziono plików Painkillera w %s. Wybierz folder gry w launcherze."), game));
            return;
        }
        if (!displayApplied) {
            displayApplied = true;
            applyDisplay();
            controls.postDelayed(boot, 50);
            return;
        }
        File userdata = new File(userdataDir());
        // A selected game folder can be anywhere; the separate save folder may not exist yet.
        if (!userdata.isDirectory() && !userdata.mkdirs() && !userdata.isDirectory()) {
            refuse(String.format(say("Could not create the Painkiller save and log folder: %s.",
                "Не удалось создать папку сохранений и журнала Painkiller: %s.",
                "Ordner für Painkiller-Spielstände und -Protokolle konnte nicht erstellt werden: %s.", "Impossible de créer le dossier des sauvegardes et journaux de Painkiller : %s.", "Impossibile creare la cartella di salvataggi e log di Painkiller: %s.",
                "No se ha podido crear la carpeta de partidas y registros de Painkiller: %s.", "Složku pro uložené pozice a protokoly Painkilleru se nepodařilo vytvořit: %s.", "Nie udało się utworzyć folderu zapisów i dzienników Painkillera: %s."), userdata));
            return;
        }
        if (!fixesChecked) {
            fixesChecked = true;
            final boolean fixes = launcherFlag("fixes", true), gameplay = launcherFlag("fixes_gameplay", false);
            final int generation = ++scriptsGeneration;
            final long executableRequest = ExecutableImages.begin();
            final Launch preparingLaunch = launch;
            final Intent preparingIntent = getIntent();
            final String preparingUserdata = userdataDir();
            final String preparingMount = mounted;
            final String preparingFd = android.system.Os.getenv("PORT_MOUNT_FD_GAME");
            final String preparingSidecar = android.system.Os.getenv("PORT_PART_GAME");
            fixesFound = FixPack.present(this);
            final boolean carried = fixesFound;
            android.util.Log.i("painkiller", "fix compilation: " + FixPack.choice(fixes, gameplay) + " carried=" + fixesFound);
            scriptsPreparing = true;
            new Thread(() -> {
                String configFailure = null;
                if (mod != null) try { ModConfig.prepare(game, mod, new File(preparingUserdata)); }
                catch (IOException | RuntimeException e) { configFailure = e.toString(); }
                final ExecutableCheck.Result executables = ExecutableWarning.inspect(this, game, mod,
                    preparingMount, preparingFd, preparingSidecar);
                File executableImages = null;
                String executableFailure = null;
                List<String> layoutFiles = null;
                try {
                    executableImages = ExecutableImages.prepare(game, new File(getCacheDir(), "unchecked-images"),
                        preparingMount, preparingFd, preparingSidecar, executables, executableRequest);
                } catch (ExecutableImages.LayoutException e) {
                    layoutFiles = e.files;
                    executableFailure = e.toString();
                    android.util.Log.w("painkiller", "[port] exe layout refused: " + e.files);
                } catch (IOException | RuntimeException e) {
                    executableFailure = e.toString();
                    android.util.Log.w("painkiller", "could not prepare non-reference PE images: " + e);
                }
                final File preparedImages = executableImages;
                final String imagesProblem = executableFailure;
                final List<String> incompatibleFiles = layoutFiles;
                File layer = null;
                GameScripts scripts = null;
                boolean conflict = false;
                try {
                    long build;
                    try { build = getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime; }
                    catch (android.content.pm.PackageManager.NameNotFoundException e) { throw new IOException(e); }
                    if (preparingMount != null && !preparingMount.isEmpty()) {
                        if (preparingFd == null || !preparingFd.matches("[0-9]+") || preparingSidecar == null)
                            throw new IOException("missing mount descriptor or sidecar");
                        scripts = GameScripts.inspectMounted(new File(preparingMount),
                            new File("/proc/self/fd/" + preparingFd), new File(preparingSidecar), mod,
                            getAssets().open("port/stock-scripts.txt"));
                    } else if (mod != null) {
                        scripts = GameScripts.inspectEffective(game, mod, getAssets().open("port/stock-scripts.txt"));
                    } else {
                        scripts = GameScripts.inspectCached(game, getAssets().open("port/stock-scripts.txt"),
                            new File(getFilesDir(), "game-scripts.cache"), build);
                    }
                    try {
                        conflict = scripts.conflicts(FixPack.paths(this, carried && fixes, carried && gameplay));
                    } catch (IOException | RuntimeException e) {
                        // Inspection succeeded: retain its loader decision even if assets cannot be listed.
                        conflict = true;
                        android.util.Log.w("painkiller", "fix compilation paths: " + e);
                    }
                    android.util.Log.i("painkiller", "game scripts: " + (scripts.modded ? "modded" : "stock")
                        + ", " + scripts.changed.size() + " changed" + (conflict ? ", fix compilation skipped" : ""));
                } catch (IOException | RuntimeException e) {
                    scripts = null;
                    // Unknown mod content must never receive the stock port loader or Fix Compilation.
                    if (mod != null) conflict = true;
                    android.util.Log.w("painkiller", "game scripts: stock fallback: " + e);
                }
                if (!conflict && carried && (fixes || gameplay)) {
                    try { layer = FixPack.prepare(this, fixes, gameplay); }
                    catch (IOException | RuntimeException e) {
                        android.util.Log.w("painkiller", "fix compilation: " + e);
                    }
                }
                final String configProblem = configFailure;
                final File ready = layer;
                final GameScripts checked = scripts;
                final boolean skipped = conflict;
                runOnUiThread(() -> {
                    if (generation != scriptsGeneration || ended || started || isFinishing()
                        || isDestroyed() || current.get() != this) return;
                    scriptsPreparing = false;
                    if (launch != preparingLaunch || getIntent() != preparingIntent || !game.equals(gameFolder())
                        || !Objects.equals(preparingUserdata, userdataDir())
                        || !Objects.equals(selectedMod, selectedModId())
                        || fixes != launcherFlag("fixes", true) || gameplay != launcherFlag("fixes_gameplay", false)
                        || !Objects.equals(preparingMount, android.system.Os.getenv("PORT_MOUNT_GAME"))
                        || !Objects.equals(preparingFd, android.system.Os.getenv("PORT_MOUNT_FD_GAME"))
                        || !Objects.equals(preparingSidecar, android.system.Os.getenv("PORT_PART_GAME"))) {
                        resetPreparation();
                        startGame();
                        return;
                    }
                    if (configProblem != null) {
                        refuse("Could not prepare the mod config in the save folder: " + configProblem);
                        return;
                    }
                    if (imagesProblem != null) {
                        resetPreparation();
                        List<String> names = incompatibleFiles != null ? incompatibleFiles : new java.util.ArrayList<>();
                        if (incompatibleFiles == null) for (ExecutableCheck.Finding finding : executables.unsupported)
                            if (finding.mod == null) names.add(finding.name);
                        executableDialog = ExecutableWarning.refusal(this, names, incompatibleFiles != null, uiLanguage, () -> {
                            executableDialog = null;
                            if (generation == scriptsGeneration) { ended = true; toLauncher(); }
                        });
                        return;
                    }
                    modLoader = checked != null ? checked.modLoader : mod != null;
                    preparedExecutableImages = preparedImages;
                    fixesLayer = ready;
                    fixesChoice = ready != null ? FixPack.choice(fixes, gameplay) : "";
                    android.util.Log.i("painkiller", "fix compilation layer " + ready);
                    if (skipped && (fixes || gameplay)) {
                        Toast.makeText(this, say(
                            "Modified game scripts found: the mod's own files are used, Fix Compilation is off",
                            "Найдены изменённые скрипты: используются файлы мода, Fix Compilation отключён",
                            "Geänderte Spielskripte gefunden: Die Dateien der Mod werden verwendet, Fix Compilation ist aus",
                            "Scripts modifiés détectés : les fichiers du mod sont utilisés, Fix Compilation est désactivée",
                            "Script modificati rilevati: vengono usati i file della mod, Fix Compilation è disattivata",
                            "Scripts modificados: se usan los archivos del mod, Fix Compilation está desactivado",
                            "Nalezeny upravené skripty: používají se soubory modu, Fix Compilation je vypnuta",
                            "Wykryto zmienione skrypty: używane są pliki moda, Fix Compilation jest wyłączone"),
                            Toast.LENGTH_LONG).show();
                    }
                    if (executables.showDialog()) {
                        executableDialog = ExecutableWarning.show(this, executables, uiLanguage, () -> {
                            executableDialog = null;
                            if (generation == scriptsGeneration) startGame();
                        });
                    } else startGame();
                });
            }, "GameScripts").start();
            return;
        }
        try {
            android.system.Os.setenv("PK_MODS", fixesLayer != null ? fixesLayer.getAbsolutePath() : "", true);
            android.system.Os.setenv("PK_MOD", mod != null ? mod.getAbsolutePath() : "", true);
        } catch (android.system.ErrnoException e) {
            android.util.Log.w("painkiller", "PK_MODS: " + e);
        }
        boolean upgradeResetColor = false;
        try {
            UpgradeMigration.Outcome upgrade = modLoader || mod != null ? null : GameLanguage.prepareForStart(this, game, userdata);
            if (upgrade != null && upgrade.adopted != null) {
                Locale deviceLocale = android.content.res.Resources.getSystem().getConfiguration().getLocales().get(0);
                launchLanguage = GameLanguage.resolve(upgrade.adopted, deviceLocale == null ? "" : deviceLocale.getLanguage());
                setUiLanguage(launchLanguage);
                try {
                    android.system.Os.setenv("PORT_LANGUAGE", launchLanguage, true);
                } catch (android.system.ErrnoException e) {
                    android.util.Log.w("painkiller", "game language environment", e);
                }
            }
            upgradeResetColor = upgrade != null && upgrade.memoryReset;
        } catch (RuntimeException e) {
            android.util.Log.w("painkiller", "upgrade", e);
        }
        try {
            writeLanguageLoader(userdata, upgradeResetColor);
        } catch (IOException e) {
            android.util.Log.w("painkiller", "cannot prepare language loader", e);
            refuse(say("Could not prepare the game language in the save folder.",
                "Не удалось подготовить язык игры в папке сохранений.",
                "Spielsprache konnte im Speicherordner nicht vorbereitet werden.", "Impossible de préparer la langue du jeu dans le dossier des sauvegardes.", "Impossibile predisporre la lingua del gioco nella cartella dei salvataggi.",
                "No se ha podido preparar el idioma del juego en la carpeta de partidas.", "Jazyk hry se nepodařilo připravit ve složce uložených pozic.", "Nie udało się przygotować języka gry w folderze zapisów."));
            return;
        }
        reportPreviousExit();
        SharedPreferences prefs = prefs();
        int render = clamp(prefs.getInt("renderScale", 100), 25, 100);
        int ui = clamp(prefs.getInt("uiPercent", 100), 100, 150);
        int[] logical = PortDisplay.logical(width, height, ui);
        if (launch != null) launch.starting();
        android.util.Log.i("painkiller", "start game=" + game + " renderer=" + (launch != null ? launch.renderer() : null));
        nativePortValues(portValues());
        int rc = nativeStart(game.getAbsolutePath(), imagesDir(), userdata.getAbsolutePath(),
            getAssets(), false, render, logical[0], logical[1],
            prefs.getBoolean("fsrWorld", false), prefs.getBoolean("fsrUi", false));
        if (rc != 0) {
            if (mod != null && !mod.isDirectory()) {
                refuse(org.painkiller.port.launcher.Mods.missingMessage(this));
                return;
            }
            refuse(String.format(Locale.ROOT, say("Could not start the game: error %d.", "Не удалось запустить игру: ошибка %d.",
                "Spiel konnte nicht gestartet werden: Fehler %d.", "Impossible de lancer le jeu : erreur %d.", "Impossibile avviare il gioco: errore %d.",
                "No se ha podido iniciar el juego: error %d.", "Hru se nepodařilo spustit: chyba %d.", "Nie udało się uruchomić gry: błąd %d."), rc));
            return;
        }
        started = true;
        if (status != null) status.setVisibility(View.GONE);
        controls.post(statusPoll);
        maybeHelp();
    }

    /** Only stock loaders receive launcher language/color hooks; preserve mod file identity. */
    private void writeLanguageLoader(File userdata, boolean upgradeResetColor) throws IOException {
        File scripts = new File(userdata, "overlay/Data/LScripts");
        Files.createDirectories(scripts.toPath());
        File port = new File(scripts, "Port");
        Files.createDirectories(port.toPath());
        if (modLoader) {
            Files.deleteIfExists(new File(scripts, "Loader.lua").toPath());
            android.util.Log.i("painkiller", "mod loader: original files; launcher language and color reset skipped");
            return;
        }
        File temporary = File.createTempFile("loader-", ".tmp", scripts);
        try {
            try (InputStream script = getAssets().open("port/Loader.lua");
                 FileOutputStream out = new FileOutputStream(temporary)) {
                StringBuilder prefix = new StringBuilder();
                prefix.append("local launcherLanguage = \"").append(launchLanguage).append("\"\n");
                if (upgradeResetColor) prefix.append("local upgradeResetColor = true\n");
                out.write(prefix.toString().getBytes(StandardCharsets.US_ASCII));
                byte[] buffer = new byte[4096];
                for (int n; (n = script.read(buffer)) != -1;) out.write(buffer, 0, n);
            }
            Files.move(temporary.toPath(), new File(scripts, "Loader.lua").toPath(),
                StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temporary.toPath());
        }
    }

    /** The launcher's game folder (Bin and Data of the installed game); the port's default without it. */
    private File gameFolder() {
        File folder = launch != null ? launch.folder("game") : null;
        return folder != null ? folder : new File("/sdcard/Painkiller/game");
    }

    /** A path below a folder, matched without regard to case as the native file layer matches it. */
    private static boolean exists(File root, String relative) {
        File at = root;
        for (String name : relative.split("/")) {
            File exact = new File(at, name);
            if (exact.exists()) { at = exact; continue; }
            String[] names = at.list();
            File found = null;
            if (names != null) for (String each : names) if (each.equalsIgnoreCase(name)) { found = new File(at, each); break; }
            if (found == null) return false;
            at = found;
        }
        return true;
    }

    /** PE inputs are checked base files, or this start's validated copies of those same base files. */
    private String imagesDir() {
        String extra = getIntent() == null ? null : getIntent().getStringExtra("images");
        if (extra != null && !extra.isEmpty()) android.util.Log.w("painkiller", "[port] ignored images extra: PE inputs come from the selected base game");
        return preparedExecutableImages == null ? "" : preparedExecutableImages.getAbsolutePath();
    }

    /** Default stays userdata. A QA extra is a single path segment and does not move the default. */
    private String userdataDir() {
        String mod = selectedModId();
        if (org.painkiller.port.launcher.Mods.validId(mod))
            return org.painkiller.port.launcher.Mods.userdata(this, mod).getAbsolutePath();
        String extra = getIntent() == null ? null : getIntent().getStringExtra("userdata");
        if (extra != null && extra.matches("[A-Za-z0-9_-]{1,32}")) return "/sdcard/Painkiller/" + extra;
        return "/sdcard/Painkiller/userdata";
    }

    private String selectedModId() {
        return getIntent() == null ? null : getIntent().getStringExtra("painkiller_mod");
    }

    private boolean storageGranted() {
        if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager();
        return checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private void reportPreviousExit() {
        if (Build.VERSION.SDK_INT < 30) return;
        ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (manager == null) return;
        List<ApplicationExitInfo> exits = manager.getHistoricalProcessExitReasons(getPackageName(), 0, 1);
        if (!exits.isEmpty()) nativePreviousExit(exits.get(0).getReason());
    }

    private void applyDisplay() {
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode[] modes = display.getSupportedModes();
        Display.Mode current = display.getMode();
        displayHz = current.getRefreshRate();
        java.util.TreeSet<Float> rates = new java.util.TreeSet<>();
        rates.add(displayHz);
        for (Display.Mode mode : modes) {
            if (mode.getPhysicalWidth() == current.getPhysicalWidth() && mode.getPhysicalHeight() == current.getPhysicalHeight())
                rates.add(mode.getRefreshRate());
        }
        float[] hz = new float[rates.size()];
        int index = 0;
        for (float rate : rates) hz[index++] = rate;
        nativeDisplayRates(hz, displayHz);
        SharedPreferences p = prefs();
        float savedCap = p.getFloat("fpsCap", -1f);
        int legacy = p.getInt("fpsIndex", -1);
        int[] migrated = new int[1];
        float cap = nativeResolveCap(savedCap, legacy, displayHz, migrated);
        // Apply the 60 FPS default once to profiles that previously ran uncapped.
        boolean default60Applied = p.getBoolean("fpsDefault60Applied", false);
        if (!default60Applied && cap >= 999.5f) cap = 60f;
        if (!default60Applied || cap != savedCap || p.contains("refreshHz") || p.contains("fpsIndex"))
            p.edit().putFloat("fpsCap", cap).putBoolean("fpsDefault60Applied", true)
                .remove("fpsIndex").remove("refreshHz").apply();
        nativeConfigure(cap);
        if (started) nativePortSync(p.getBoolean("touchVisible", true), displayHz);
    }

    private void maybeHelp() {
        if (prefs().getBoolean("gestureHelpShown", false) || controls == null) return;
        prefs().edit().putBoolean("gestureHelpShown", true).commit();
        TextView help = label("Касание — курсор и щелчок. Сдвиг — обзор. Жест от края остаётся «Назад» внутри игры.");
        help.setBackgroundColor(0xE0141820);
        help.setPadding(dp(12), dp(8), dp(12), dp(8));
        FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(-1, -2);
        params.gravity = Gravity.TOP;
        params.topMargin = dp(28);
        params.leftMargin = dp(16);
        params.rightMargin = dp(16);
        FrameLayout frame = (FrameLayout) controls.getParent();
        frame.addView(help, params);
        controls.postDelayed(() -> frame.removeView(help), 8000);
    }

    private void attachEditor(FrameLayout frame) {
        editor = new EditText(this) {
            @Override public InputConnection onCreateInputConnection(EditorInfo info) {
                InputConnection connection = super.onCreateInputConnection(info);
                if (connection == null) return null;
                return new InputConnectionWrapper(connection, false) {
                    @Override public boolean deleteSurroundingText(int before, int after) {
                        if (editor.length() != 0) return super.deleteSurroundingText(before, after);
                        for (int i = 0; i < Math.min(32, before); ++i) nativeDelete();
                        for (int i = 0; i < Math.min(32, after); ++i) nativeText("\u007F");
                        return true;
                    }
                    @Override public boolean deleteSurroundingTextInCodePoints(int before, int after) {
                        if (editor.length() != 0) return super.deleteSurroundingTextInCodePoints(before, after);
                        return deleteSurroundingText(before, after);
                    }
                };
            }
        };
        editor.setAlpha(0f);
        editor.setBackgroundColor(Color.TRANSPARENT);
        editor.setImeOptions(EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_ACTION_DONE);
        editor.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD |
            InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        editor.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            @Override public void onTextChanged(CharSequence s, int start, int before, int count) {
                if (editorMute || s == null || !editorShown) return;
                for (int i = 0; i < before; ++i) nativeDelete();
                if (count > 0) nativeText(s.subSequence(start, start + count).toString());
            }
            @Override public void afterTextChanged(Editable s) { }
        });
        editor.setOnKeyListener((view, key, event) -> {
            if (event.getAction() != KeyEvent.ACTION_DOWN) return false;
            if (key == KeyEvent.KEYCODE_DEL && editor.length() == 0) { nativeDelete(); return true; }
            if (key == KeyEvent.KEYCODE_ENTER) { nativeText("\n"); return true; }
            return false;
        });
        editor.setOnEditorActionListener((view, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_DONE) { nativeTextEditorClose(); return true; }
            return false;
        });
        frame.addView(editor, new FrameLayout.LayoutParams(1, 1));
        editor.setVisibility(View.INVISIBLE);
    }

    private void pollEditor() {
        if (!started || editor == null) return;
        long target = nativeTextEditorTarget();
        if (target == editorTarget) return;
        editorTarget = target;
        editorShown = target != 0;
        InputMethodManager imm = (InputMethodManager) getSystemService(INPUT_METHOD_SERVICE);
        if (editorShown) {
            int kind = (int)(target >>> 32);
            int inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
            if (kind == 2) inputType |= InputType.TYPE_TEXT_VARIATION_PASSWORD;
            else if (kind == 3) inputType = InputType.TYPE_CLASS_NUMBER;
            editorMute = true;
            editor.setText("");
            editor.setRawInputType(inputType);
            editorMute = false;
            editor.setVisibility(View.VISIBLE);
            editor.requestFocus();
            if (imm != null) imm.restartInput(editor);
            editor.post(this::showEditorKeyboard);
        } else {
            if (imm != null) imm.hideSoftInputFromWindow(editor.getWindowToken(), 0);
            editor.clearFocus();
            editor.setVisibility(View.INVISIBLE);
        }
    }

    private void showEditorKeyboard() {
        if (!editorShown || !resumed || nativeTextEditorTarget() != editorTarget || !editor.hasFocus()) return;
        InputMethodManager imm = (InputMethodManager) getSystemService(INPUT_METHOD_SERVICE);
        if (imm != null) imm.showSoftInput(editor, InputMethodManager.SHOW_IMPLICIT);
    }

    /** GameControls.Host: the layout editor's tools over the controls' preview (the UT3 port's editor). */
    @Override public void showLayoutEditor(GameControls view) {
        closeLayoutEditor();
        dismissSettings();
        layoutEditor = new TouchLayoutEditor(this, view);
        int width = Math.min(root.getWidth(), Math.round(330 * getResources().getDisplayMetrics().density));
        FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(width, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        root.addView(layoutEditor, params);
    }
    @Override public void refreshLayoutEditor() { if (layoutEditor != null) layoutEditor.refresh(); }
    @Override public void closeLayoutEditor() {
        if (layoutEditor != null) { root.removeView(layoutEditor); layoutEditor = null; }
    }

    private void dismissSettings() {
        if (settings == null) return;
        View panel = (View) settings.getTag();
        FrameLayout frame = (FrameLayout) controls.getParent();
        frame.removeView(settings);
        if (panel != null) frame.removeView(panel);
        settings = null;
    }

    /** The values the Android page shows, in its integer units. */
    /** A bool option of the launcher's card (port.json options[]). */
    private boolean launcherFlag(String key, boolean otherwise) {
        String value = null;
        try {
            value = org.painkiller.port.launcher.Launch.option(this, key);
        } catch (RuntimeException e) {
            android.util.Log.w("painkiller", "option " + key + ": " + e);
        }
        if (value == null || value.isEmpty()) return otherwise;
        return "1".equals(value) || "true".equalsIgnoreCase(value);
    }

    private String portValues() {
        SharedPreferences p = prefs();
        StringBuilder out = new StringBuilder();
        out.append("fixesFound=").append(fixesFound ? 1 : 0).append('\n');
        out.append("fixes=").append(fixesChoice.contains("fixes") ? 1 : 0).append('\n');
        out.append("fixesGameplay=").append(fixesChoice.contains("gameplay") ? 1 : 0).append('\n');
        out.append("renderScale=").append(clamp(p.getInt("renderScale", 100), 25, 100)).append('\n');
        out.append("uiPercent=").append(clamp(p.getInt("uiPercent", 100), 100, 150)).append('\n');
        out.append("aspect=").append(p.getInt("aspect", 0)).append('\n');
        out.append("fsrWorld=").append(p.getBoolean("fsrWorld", false) ? 1 : 0).append('\n');
        out.append("fsrUi=").append(p.getBoolean("fsrUi", false) ? 1 : 0).append('\n');
        out.append("fpsCap=").append(Math.round(p.getFloat("fpsCap", 60f))).append('\n');
        out.append("displayHz=").append(displayHz).append('\n');
        out.append("displayWidth=").append(width).append('\n');
        out.append("displayHeight=").append(height).append('\n');
        out.append("playerFov=").append(p.getInt("playerFov", 0)).append('\n');
        out.append("weaponFov=").append(p.getInt("weaponFov", 0)).append('\n');
        out.append("hudScale=").append(p.getInt("hudScale", 100)).append('\n');
        out.append("autoJump=").append(p.getInt("autoJump", 0)).append('\n');
        out.append("gyroMode=").append(p.getInt("gyroMode", 0)).append('\n');
        out.append("gyroPct=").append(p.getInt("gyroPct", 100)).append('\n');
        out.append("cheats=").append(p.getBoolean("cheats", false) ? 1 : 0).append('\n');
        out.append("touchVisible=").append(p.getBoolean("touchVisible", true) ? 1 : 0).append('\n');
        out.append("touchLeft=").append(p.getBoolean("touchLeft", false) ? 1 : 0).append('\n');
        out.append("touchLookPct=").append(GameControls.lookPercent(p)).append('\n');
        out.append("touchOpacityPct=").append(Math.round(clamp(p.getFloat("touchOpacity", .65f), .2f, 1f) * 100)).append('\n');
        out.append("touchScalePct=").append(Math.round(clamp(p.getFloat("touchScale", 1f), .65f, 1.6f) * 100)).append('\n');
        out.append("touchInvertY=").append(p.getBoolean("touchInvertY", false) ? 1 : 0).append('\n');
        out.append("touchStaticStick=").append(p.getBoolean("touchStaticStick", false) ? 1 : 0).append('\n');
        out.append("touchAcceleration=").append(p.getBoolean("touchAcceleration", true) ? 1 : 0).append('\n');
        out.append("weaponTap=").append(p.getInt("weaponTap", 1)).append('\n');
        out.append("weaponWheel=").append(p.getBoolean("weaponWheel", true) ? 1 : 0).append('\n');
        out.append("weaponSwipe=").append(p.getBoolean("weaponSwipe", true) ? 1 : 0).append('\n');
        out.append("weaponButtons=").append(p.getBoolean("weaponButtons", true) ? 1 : 0).append('\n');
        return out.toString();
    }

    private void setUiLanguage(String language) {
        if (language.equals(uiLanguage)) return;
        uiLanguage = language;
        if (controls != null) controls.refreshLanguage();
    }

    /** The page's answer: settings in its units, then commands. */
    private void applyPortReply(String reply) {
        SharedPreferences p = prefs();
        SharedPreferences.Editor e = p.edit();
        boolean settings = false, touch = false, pace = false, bloomWarning = false;
        java.util.List<String> commands = new java.util.ArrayList<>();
        for (String line : reply.split("\n")) {
            if (line.startsWith("!")) { commands.add(line.substring(1)); continue; }
            int eq = line.indexOf('=');
            if (eq <= 0) continue;
            String key = line.substring(0, eq);
            int value;
            try { value = Integer.parseInt(line.substring(eq + 1).trim()); } catch (NumberFormatException bad) { continue; }
            if ("uiLanguage".equals(key)) {
                String language = GameLanguage.codeForId(value);
                setUiLanguage(language == null ? "en" : language);
                continue;
            }
            settings = true;
            if (key.matches("pad[0-9]{1,2}")) {
                if (physical != null) physical.command(Integer.parseInt(key.substring(3)), value);
                continue;
            }
            switch (key) {
            case "aspect": e.putInt("aspect", PortDisplay.aspect(value)); break;
            case "bloomWarning": bloomWarning = value != 0; break;
            case "renderScale": e.putInt("renderScale", clamp(value, 25, 100)); break;
            case "uiPercent": e.putInt("uiPercent", clamp(value, 100, 150)); break;
            case "fsrWorld": e.putBoolean("fsrWorld", value != 0); break;
            case "fsrUi": e.putBoolean("fsrUi", value != 0); break;
            case "fpsCap":
                if (value == -2 || value == -3 || (value >= 0 && value <= 1000)) {
                    e.putFloat("fpsCap", value).remove("fpsIndex");
                    pace = true;
                }
                break;
            case "playerFov": e.putInt("playerFov", value == 0 ? 0 : clamp(value, 60, 130)); break;
            case "weaponFov": e.putInt("weaponFov", value == 0 ? 0 : clamp(value, 45, 130)); break;
            case "hudScale": e.putInt("hudScale", clamp(value, 50, 200)); touch = true; break;
            case "autoJump": e.putInt("autoJump", clamp(value, 0, 2)); break;
            case "gyroMode": e.putInt("gyroMode", clamp(value, 0, 4)); break;
            case "gyroPct": e.putInt("gyroPct", clamp(value, 10, 300)); break;
            case "cheats": e.putBoolean("cheats", value != 0); break;
            case "touchVisible": e.putBoolean("touchVisible", value != 0); touch = true; break;
            case "touchLeft": e.putBoolean("touchLeft", value != 0); touch = true; break;
            case "touchLookPct": e.putInt("touchLookPct", clamp(value, 20, 300)).remove("touchLook"); touch = true; break;
            case "touchOpacityPct": e.putFloat("touchOpacity", clamp(value, 20, 100) / 100f); touch = true; break;
            case "touchScalePct": e.putFloat("touchScale", clamp(value, 65, 160) / 100f); touch = true; break;
            case "touchInvertY": e.putBoolean("touchInvertY", value != 0); touch = true; break;
            case "touchStaticStick": e.putBoolean("touchStaticStick", value != 0); touch = true; break;
            case "touchAcceleration": e.putBoolean("touchAcceleration", value != 0); touch = true; break;
            case "weaponTap": e.putInt(key, clamp(value, 0, 2)); touch = true; break;
            case "weaponWheel": case "weaponSwipe": case "weaponButtons":
                e.putBoolean(key, value != 0); touch = true; break;
            default: break;
            }
        }
        if (!settings && commands.isEmpty()) return;
        e.commit();
        bloomWarningPending |= bloomWarning;
        showBloomWarning();
        if (touch && controls != null) controls.reloadSettings();
        if (pace) nativeConfigure(p.getFloat("fpsCap", 60f));
        updateGyro();
        if (touch) offerTouchControls();
        if (p.getBoolean("cheats", false)) hintOnce("cheatsHintSeen",
            "In a single-player level, press Pause and choose Cheats.",
            "В одиночном уровне нажмите «Паузу» и выберите «Читы».",
            "Drücke im Einzelspieler Pause und wähle Cheats.", "En solo, mettez la partie en pause et choisissez Triche.", "In un livello per giocatore singolo, metti in pausa e scegli Trucchi.",
            "En un nivel de un jugador, pulsa Pausa y elige Trucos.", "V úrovni pro jednoho hráče stiskněte Pauza a vyberte Cheaty.", "Na poziomie dla jednego gracza naciśnij Pauza i wybierz Kody.");
        nativePortValues(portValues());
        for (String command : commands) {
            android.util.Log.i("painkiller", "options page: " + command);
            if (command.equals("edit_layout") && controls != null) controls.editLayout();
            else if (command.equals("restart")) restart();
            else if (command.startsWith("pad_page_")) physical.padPage(command.equals("pad_page_on"));
        }
    }

    private void restart() {
        /* The launcher (its own process) starts the game again in a fresh one, as its Play button
           would: an alarm's pending intent may not start an activity from the background (Android 15
           blocks it for this target SDK), and the package's launch intent is the launcher now. */
        if (launch != null) {
            android.util.Log.i("painkiller", "restart through the launcher");
            Launch.openLauncher(this, launch.distribution(), true);
            finish();
            android.os.Process.killProcess(android.os.Process.myPid());
            return;
        }
        Intent again = new Intent(getIntent()).setClass(this, GameActivity.class);
        again.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        PendingIntent pending = PendingIntent.getActivity(this, 0, again,
            PendingIntent.FLAG_ONE_SHOT | PendingIntent.FLAG_IMMUTABLE);
        AlarmManager alarms = (AlarmManager) getSystemService(ALARM_SERVICE);
        if (alarms != null) alarms.set(AlarmManager.RTC, System.currentTimeMillis() + 400, pending);
        finishAffinity();
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    private TextView label(String value) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextColor(0xFFF8F1E3);
        view.setTextSize(14);
        view.setPadding(0, dp(6), 0, dp(2));
        return view;
    }

    private SeekBar seek(int min, int max, int progress) {
        SeekBar bar = new SeekBar(this);
        bar.setMax(max - min);
        bar.setProgress(Math.max(0, Math.min(max - min, progress)));
        return bar;
    }

    private CheckBox check(String caption, boolean value) {
        CheckBox box = new CheckBox(this);
        box.setText(caption);
        box.setTextColor(0xFFF8F1E3);
        box.setChecked(value);
        return box;
    }

    private Button button(String caption, Runnable action) {
        Button button = new Button(this);
        button.setText(caption);
        button.setAllCaps(false);
        button.setOnClickListener(v -> action.run());
        return button;
    }

    private LinearLayout.LayoutParams weight() {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1);
        params.leftMargin = dp(4);
        params.rightMargin = dp(4);
        return params;
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    private static int clamp(int value, int min, int max) { return Math.max(min, Math.min(max, value)); }
    private static float clamp(float value, float min, float max) { return Math.max(min, Math.min(max, value)); }

    @Override public boolean onTouchEvent(MotionEvent event) { return true; }
}
