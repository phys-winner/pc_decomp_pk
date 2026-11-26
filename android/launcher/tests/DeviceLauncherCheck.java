package port.launcher;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.View;
import android.widget.TextView;
import android.view.accessibility.AccessibilityNodeInfo;
import java.io.File;
import java.lang.reflect.Method;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

/** Instrumentation of the real launcher and drivers in a private package with no game activity. */
public final class DeviceLauncherCheck extends Instrumentation {
    /** -e pauseMs N: hold the screen N ms at the marked points ("LauncherCheck: SCREEN <name>") for screenshots. */
    private long pause;

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        try { pause = Long.parseLong(args == null ? "0" : args.getString("pauseMs", "0")); } catch (NumberFormatException e) { pause = 0; }
        start();
    }

    private void screen(String name) {
        if (pause <= 0) return;
        waitForIdleSync();
        android.util.Log.i("LauncherCheck", "SCREEN " + getTargetContext().getPackageName() + " " + name);
        SystemClock.sleep(pause);
    }

    public static final class Hooks implements PortHooks {
        static String blocked = "";
        @Override public String rendererProblem(Context context, String mode, String gpu, String driver) {
            return mode.equals(blocked) ? "Known GPU issue: select another renderer" : null;
        }
    }

    /** The base's own test backend: selective (it would convert only what the renderer lacks); this check never
     *  converts, the offer's text and the launcher's choice are what it looks at. */
    public static final class Backend implements TextureBackend {
        public Scan scan(File game) { Scan s = new Scan(); s.textures = 3; return s; }
        @Override public boolean selective() { return true; }
        public int convert(File game, int format, int threads) { throw new AssertionError("unexpected conversion"); }
        public int undo(File game) { throw new AssertionError("unexpected removal"); }
        public void cancel() {}
        public long[] progress() { return new long[4]; }
        public String message() { return ""; }
    }

    private static void require(boolean value, String message) {
        if (!value) throw new AssertionError(message);
    }

    private AccessibilityNodeInfo node(String label) {
        AccessibilityNodeInfo root = getUiAutomation().getRootInActiveWindow();
        if (root == null) return null;
        for (AccessibilityNodeInfo n : root.findAccessibilityNodeInfosByText(label))
            if (n.getText() != null && label.equalsIgnoreCase(n.getText().toString())) return n;
        return null;
    }

    /** A node that sits in a container which must be scrolled (a ScrollView reports itself
     *  scrollable only when its content is larger than it): on a short screen the stacked button
     *  bar of a dialog was such a container. */
    private static boolean behindScrolling(AccessibilityNodeInfo node) {
        for (AccessibilityNodeInfo parent = node == null ? null : node.getParent(); parent != null; parent = parent.getParent())
            if (parent.isScrollable()) return true;
        return false;
    }

    /** Clicks the node with this label once it is there; the MD5 dialog closing under the import dialog
     *  can hand out a Cancel node that no longer acts (seen on the realme RMX3851), so it tries again. */
    private boolean click(String label) {
        long until = SystemClock.elapsedRealtime() + 12000;
        do {
            AccessibilityNodeInfo n = node(label);
            if (n != null && n.performAction(AccessibilityNodeInfo.ACTION_CLICK)) return true;
            SystemClock.sleep(150);
        } while (SystemClock.elapsedRealtime() < until);
        return false;
    }

    /** Some node of the active window contains this text. */
    private boolean shows(String part) {
        long until = SystemClock.elapsedRealtime() + 12000;
        do {
            AccessibilityNodeInfo root = getUiAutomation().getRootInActiveWindow();
            if (root != null && !root.findAccessibilityNodeInfosByText(part).isEmpty()) return true;
            SystemClock.sleep(100);
        } while (SystemClock.elapsedRealtime() < until);
        return false;
    }

    private static TextView textView(View view, String part) {
        if (view instanceof TextView && ((TextView)view).getText().toString().contains(part)) return (TextView)view;
        if (view instanceof android.view.ViewGroup) {
            android.view.ViewGroup group = (android.view.ViewGroup)view;
            for (int i = 0; i < group.getChildCount(); i++) {
                TextView hit = textView(group.getChildAt(i), part);
                if (hit != null) return hit;
            }
        }
        return null;
    }

    /** The renderer failure policy on the device: no offer for an ordinary crash; for a failure record of the last
     *  start (the failed renderer under an earlier id, an alias) the real dialog with the renderer's title, the
     *  reason and "Start with <next available renderer>"; pressing it saves that renderer as the choice and marks
     *  the offer answered. The next renderer is worked out here from the rows, not by Renderers.next. */
    private String checkRendererFailure(Context c, Activity a, Spec spec, Gpu gpu, Spec.Distribution d) throws Exception {
        require(spec.rendererFailureWindowMs == 45000, "renderers.failureWindowSeconds read: " + spec.rendererFailureWindowMs);
        File dir = State.folder(c);
        Method offer = LauncherActivity.class.getDeclaredMethod("rendererFailureOffer");
        offer.setAccessible(true);
        Method redraw = LauncherActivity.class.getDeclaredMethod("refresh", int[].class);
        redraw.setAccessible(true);
        boolean[] shown = {false};
        Launch.recordStart(dir, d.id, Launch.build(c), "gles");
        runOnMainSync(() -> {
            try { shown[0] = (Boolean)offer.invoke(a); } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
        });
        require(!shown[0] && node("The renderer failed") == null && RendererFailure.pending(c, spec, d) == null,
            "an ordinary crash (no record) gets no offer");
        Launch.recordStart(dir, d.id, Launch.build(c), "opengl");
        String reason = "eglCreateContext: EGL_BAD_MATCH (device check)";
        RendererFailure.write(RendererFailure.file(dir, d.id), android.os.Process.myPid(), RendererFailure.START, "opengl",
            System.currentTimeMillis(), -1, reason);
        require(RendererFailure.pending(c, spec, d) != null, "the record is this start's and inside the rules");
        require(String.valueOf(Launch.lastExit(c, d)).equals("renderer failure: " + reason), "crash line: " + Launch.lastExit(c, d));
        Spec.Mode gles = spec.mode("opengl");
        require(gles != null && "gles".equals(gles.id), "the alias names the gles mode");
        String failedTitle = RendererInfo.title(gles.kind, gles.title, Texts.t(c, Texts.VK_SYSTEM), gpu.gles, gpu.vulkan, null);
        runOnMainSync(() -> {
            try { shown[0] = (Boolean)offer.invoke(a); } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
        });
        require(shown[0], "the offer is up or waits for the window");
        long until = SystemClock.elapsedRealtime() + 40000;
        while (node("The renderer failed") == null && SystemClock.elapsedRealtime() < until) SystemClock.sleep(200);
        require(node("The renderer failed") != null, "renderer failure dialog");
        /* The offer waited for the driver check (the drivers were reset above): the rows and titles as it saw them. */
        List<Renderers.Status> rows = Renderers.evaluate(c, spec, d, gpu, false);
        Map<String,String> probe = Probe.report(c);
        int at = -1;
        for (int i = 0; i < rows.size(); ++i) if (rows.get(i).mode.id.equals("gles")) at = i;
        Renderers.Status next = null;
        for (int step = 1; step <= rows.size() && next == null; ++step) {
            Renderers.Status s = rows.get((at + step) % rows.size());
            if (s.available && !s.mode.id.equals("gles")) next = s;
        }
        require(shows(failedTitle + " could not start on this device") && shows("Details: " + reason), "the failed renderer and the reason");
        runOnMainSync(() -> {
            try { redraw.invoke(a, (Object)new int[]{Texts.PLAY}); } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
            require(containsText((View)field(a, "distributions"), "The last start stopped because " + failedTitle + " failed: " + reason),
                "the card names the renderer failure instead of a crash report");
        });
        String result;
        if (next == null) {
            require(node("OK") != null && node("Cancel") == null && shows("No other renderer is available"), "nothing left: OK only");
            screen("failure");
            require(node("OK").performAction(AccessibilityNodeInfo.ACTION_CLICK), "OK");
            result = "no other renderer: OK only";
        } else {
            String nextTitle = RendererInfo.title(next.mode.kind, next.mode.title, Texts.t(c, Texts.VK_SYSTEM), gpu.gles, gpu.vulkan, probe);
            AccessibilityNodeInfo start = node("Start with " + nextTitle);
            require(start != null && node("Cancel") != null, "Start with " + nextTitle + " / Cancel");
            screen("failure");
            require(start.performAction(AccessibilityNodeInfo.ACTION_CLICK), "start with the next renderer");
            waitForIdleSync();
            SystemClock.sleep(500);
            require(next.mode.id.equals(Renderers.explicitChoice(c, spec, d, PortHooks.of(c))), "the next renderer is saved as the choice");
            result = "offered and saved " + next.mode.id + " (" + nextTitle + ")";
        }
        require("1".equals(State.read(c, State.launch(d.id)).getProperty(RendererFailure.ANSWERED)) && RendererFailure.pending(c, spec, d) == null,
            "answered: not offered again");
        /* The Play path may ask about textures for the new renderer; this build has no game to start. */
        if (node("Not now") != null) sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);
        waitForIdleSync();
        return "failed opengl (alias of gles, " + failedTitle + "): " + result;
    }

    private boolean displayed(String label) {
        long until = SystemClock.elapsedRealtime() + 12000;
        do {
            if (node(label) != null) return true;
            SystemClock.sleep(100);
        } while (SystemClock.elapsedRealtime() < until);
        return false;
    }

    private View text(View view, String label) {
        if (view instanceof TextView && label.contentEquals(((TextView)view).getText())) return view;
        if (view instanceof android.view.ViewGroup) {
            android.view.ViewGroup group = (android.view.ViewGroup)view;
            for (int i = 0; i < group.getChildCount(); i++) {
                View hit = text(group.getChildAt(i), label);
                if (hit != null) return hit;
            }
        }
        return null;
    }

    private String checkOffers(Context c, Activity a, Spec spec, Gpu gpu, Spec.Distribution d,
                               List<String> originals, boolean remember) throws Exception {
        d.textureFormats = originals;
        StringBuilder offered = new StringBuilder();
        Method offer = LauncherActivity.class.getDeclaredMethod("offerTextures", Spec.Distribution.class);
        offer.setAccessible(true);
        for (Renderers.Status status : Renderers.evaluate(c, spec, d, gpu, false)) {
            if (!status.verified) continue;
            Spec.Mode mode = status.mode;
            Renderers.choose(c, d, PortHooks.of(c), mode.id);
            Long caps = Launch.textureCaps(c, mode, gpu);
            require(caps != null, "no formats for " + mode.id);
            List<String> missing = TextureFormats.missing(caps, originals);
            boolean expected = !missing.isEmpty() && (TextureFormats.supports(caps, spec.etc2Formats)
                || TextureFormats.supports(caps, spec.astcFormats));
            boolean[] shown = {false};
            runOnMainSync(() -> {
                try { shown[0] = (Boolean)offer.invoke(a, d); }
                catch (ReflectiveOperationException e) { throw new IllegalStateException(e); }
            });
            require(shown[0] == expected, "offer for " + mode.id);
            if (shown[0]) {
                SystemClock.sleep(250);
                require(displayed("Not now"), "first-run conversion dialog");
                /* The base's backend is selective: the offer names exactly the formats this renderer lacks. */
                require(shows("Only textures in these formats are converted: " + String.join(", ", missing)),
                    "the offer names the formats it converts for " + mode.id + ": " + missing);
                if (remember) {
                    require(node("Not now").performAction(AccessibilityNodeInfo.ACTION_CLICK), "decline conversion");
                } else sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);
                waitForIdleSync();
                if (remember) {
                    runOnMainSync(() -> {
                        try { require(!(Boolean)offer.invoke(a, d), "remember decline " + mode.id); }
                        catch (ReflectiveOperationException e) { throw new IllegalStateException(e); }
                    });
                }
            }
            offered.append(mode.id).append(" missing ").append(missing).append(" offer=").append(shown[0]).append(" / ");
        }
        return offered.toString();
    }

    /** The game-mode tip on this device: the vendor by its manufacturer, the real dialog with the
     *  vendor's own tool (its controls reachable without scrolling), and the activity the "Open"
     *  button would start, by HyperOs.open's own steps and refusal rule. Nothing is opened. */
    private String checkGameModeTip(Context c, Activity a, Spec spec) throws Exception {
        int vendor = HyperOs.vendor();
        String maker = android.os.Build.MANUFACTURER.toLowerCase(java.util.Locale.ROOT);
        boolean known = maker.equals("samsung") || maker.equals("realme") || maker.equals("oppo") || maker.equals("oneplus")
            || maker.equals("vivo") || maker.equals("iqoo") || maker.equals("honor")
            || maker.equals("xiaomi") && String.valueOf(android.os.Build.VERSION.INCREMENTAL).matches("OS\\d+\\.\\d+.*");
        require(known == (vendor != HyperOs.NONE) && spec.hyperosNotice, "vendor of " + android.os.Build.MANUFACTURER);
        if (vendor == HyperOs.NONE) return "no tip for " + android.os.Build.MANUFACTURER;
        String system = HyperOs.system(vendor, android.os.Build.MANUFACTURER), tool = HyperOs.tool(vendor, 0);
        Method show = LauncherActivity.class.getDeclaredMethod("showHyperOs");
        show.setAccessible(true);
        runOnMainSync(() -> {
            try { show.invoke(a); }
            catch (ReflectiveOperationException e) { throw new IllegalStateException(e); }
        });
        require(displayed("Smoother play on " + system), "tip title for " + system);
        AccessibilityNodeInfo never = node("Don't show again"), close = node("Close"), open = tool == null ? null : node("Open " + tool);
        require(never != null && never.isCheckable() && close != null, "tip check box and Close button");
        require((tool != null) == (open != null), "Open button only with a known way in: " + tool);
        require(!behindScrolling(never) && !behindScrolling(close) && !behindScrolling(open),
            "the tip's check box and buttons are reachable without scrolling");
        AccessibilityNodeInfo window = getUiAutomation().getRootInActiveWindow();
        require(!window.findAccessibilityNodeInfosByText(HyperOs.advice(vendor, 0)).isEmpty(), "the tip names the device's own tool");
        android.util.DisplayMetrics screen = a.getResources().getDisplayMetrics();
        system += " (tip at " + screen.widthPixels + "x" + screen.heightPixels + ")";
        sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);
        waitForIdleSync();
        if (tool == null) return system + ": tip shown, text only";
        StringBuilder way = new StringBuilder();
        for (int step = 0; step < HyperOs.STEPS; ++step) {
            Intent intent = HyperOs.way(c, vendor, step);
            if (intent == null) continue;
            String refusal = HyperOs.refusal(c, intent);
            android.content.pm.ResolveInfo info = c.getPackageManager().resolveActivity(intent, 0);
            String target = info == null || info.activityInfo == null ? null : info.activityInfo.name;
            if (refusal != null) way.append("step ").append(step + 1).append(" skipped (").append(refusal).append("), ");
            else if (target == null) way.append("step ").append(step + 1).append(" does not resolve, ");
            else return system + ": tip shown, " + way + tool + " opens " + target;
        }
        return system + ": tip shown, " + way + tool + " cannot be opened here";
    }

    private static boolean containsText(View view, String value) {
        if (view instanceof TextView && ((TextView)view).getText().toString().contains(value)) return true;
        if (view instanceof android.view.ViewGroup) {
            android.view.ViewGroup group = (android.view.ViewGroup)view;
            for (int i = 0; i < group.getChildCount(); i++) if (containsText(group.getChildAt(i), value)) return true;
        }
        return false;
    }

    private static Object field(Object object, String name) {
        try {
            java.lang.reflect.Field f = object.getClass().getDeclaredField(name);
            f.setAccessible(true);
            return f.get(object);
        } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
    }

    private void openArchive(Activity activity, File file) {
        runOnMainSync(() -> {
            try {
                Method read = LauncherActivity.class.getDeclaredMethod("readArchive", android.net.Uri.class, File.class);
                read.setAccessible(true);
                read.invoke(activity, android.net.Uri.fromFile(file), file);
            } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
        });
    }

    private void waitForReader(Activity activity) {
        long until = SystemClock.elapsedRealtime() + 20000;
        boolean[] done = {false};
        do {
            runOnMainSync(() -> done[0] = field(activity, "archiveReader") == null);
            if (done[0]) return;
            SystemClock.sleep(30);
        } while (SystemClock.elapsedRealtime() < until);
        throw new AssertionError("archive worker did not finish");
    }

    private void checkArchives(Activity a, Bundle result) throws Exception {
        File folder = a.getCacheDir();
        String wrong = "00000000000000000000000000000000";
        File large = new File(folder, "large_md5_" + wrong + ".zip");
        try (java.io.RandomAccessFile fixture = new java.io.RandomAccessFile(large, "rw")) {
            fixture.setLength(512L << 20);
        }
        openArchive(a, large);
        int[] progress = {0};
        long until = SystemClock.elapsedRealtime() + 12000;
        do {
            runOnMainSync(() -> {
                Object check = field(a, "archiveCheck");
                if (check == null) return;
                android.app.AlertDialog dialog = (android.app.AlertDialog)field(check, "dialog");
                if (dialog == null || !dialog.isShowing()) return;
                android.widget.ProgressBar bar = (android.widget.ProgressBar)field(check, "bar");
                if (bar.getProgress() == 0 || bar.getProgress() == bar.getMax()) return;
                require(!bar.isIndeterminate() && text(dialog.getWindow().getDecorView(), large.getName()) != null
                    && ((TextView)field(check, "amount")).getText().toString().contains("%"), "inline MD5 bytes and percent");
                progress[0] = bar.getProgress();
                dialog.getButton(android.app.AlertDialog.BUTTON_NEGATIVE).performClick();
            });
            if (progress[0] != 0) break;
            SystemClock.sleep(20);
        } while (SystemClock.elapsedRealtime() < until);
        require(progress[0] > 0, "intermediate MD5 progress in dialog");
        waitForReader(a);
        require(field(a, "pendingZip") == null && large.length() == (512L << 20), "cancel retains original and skips import");
        require(large.delete(), "remove test archive");
        File archive = new File(folder, "fixture.zip");
        try (java.util.zip.ZipOutputStream out = new java.util.zip.ZipOutputStream(new java.io.FileOutputStream(archive))) {
            out.putNextEntry(new java.util.zip.ZipEntry("sample.dat"));
            out.write(7);
        }
        String digest = VulkanDriver.hex(java.security.MessageDigest.getInstance("MD5").digest(java.nio.file.Files.readAllBytes(archive.toPath())));
        File mismatch = new File(folder, "data_md5_" + wrong + ".zip");
        require(archive.renameTo(mismatch), "fixture rename");
        openArchive(a, mismatch);
        waitForReader(a);
        require(field(a, "pendingZip") == null && String.valueOf(field(a, "lastError")).contains(wrong), "mismatch explains expected hash");
        File good = new File(folder, "data_md5_" + digest + ".zip");
        require(mismatch.renameTo(good), "fixture rename after mismatch");
        openArchive(a, good);
        waitForReader(a);
        require(field(a, "pendingZip") != null, "retry verified archive reaches import");
        require(click("Cancel"), "dismiss import dialog");
        waitForIdleSync();
        require(good.renameTo(archive), "fixture rename without hash");
        openArchive(a, archive);
        waitForReader(a);
        require(field(a, "pendingZip") != null, "ordinary ZIP reaches import");
        require(click("Cancel"), "dismiss import dialog");
        waitForIdleSync();
        result.putString("archive", "cancel at " + progress[0] + "/1000, mismatch, verified retry, plain ZIP");
    }

    @Override public void onStart() {
        Context c = getTargetContext();
        Bundle result = new Bundle();
        try {
            State.put(c, State.CHOICES, "language", "en");
            File game = new File(c.getFilesDir(), "game");
            require(game.isDirectory() || game.mkdir(), "fixture directory");
            Activity a = startActivitySync(new Intent(c, LauncherActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra(LauncherActivity.EXTRA_SHOW, true));
            Spec spec = Spec.get(c);
            Gpu gpu = Gpu.get(c);
            View root = a.getWindow().getDecorView();
            runOnMainSync(() -> {
                android.widget.LinearLayout files = (android.widget.LinearLayout)field(a, "files");
                android.widget.LinearLayout about = (android.widget.LinearLayout)field(a, "about");
                android.view.ViewGroup column = (android.view.ViewGroup)files.getParent();
                require(about.getParent() == column && column.indexOfChild(about) == column.indexOfChild(files) + 1, "files above About");
                for (String name : Arrays.asList("renderer", "texturesBox", "options", "space"))
                    require(((android.view.ViewGroup)field(a, name)).getChildCount() == 0, "hidden without game files: " + name);
            });
            java.nio.file.Files.write(new File(game, "sample.dat").toPath(), new byte[]{1});
            runOnMainSync(() -> {
                try {
                    Method refresh = LauncherActivity.class.getDeclaredMethod("refresh");
                    refresh.setAccessible(true);
                    refresh.invoke(a);
                } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
            });

            long until = SystemClock.elapsedRealtime() + 25000;
            Map<String,String> report;
            do {
                report = Probe.report(c);
                if (report != null) break;
                SystemClock.sleep(200);
            } while (SystemClock.elapsedRealtime() < until);
            require(report != null, "missing driver report");
            result.putString("gpu", gpu.renderer + " | GLES " + Renderers.glVersion(gpu.gles) + " | " + Long.toHexString(gpu.formats));
            for (String driver : Arrays.asList("stock", "panvk", "turnip")) {
                result.putString(driver, report.get(driver + ".status") + " | " + report.get(driver + ".api")
                    + " | " + report.get(driver + ".device") + " | " + report.get(driver + ".formats") + " | "
                    + report.getOrDefault(driver + ".error", ""));
            }
            runOnMainSync(() -> {
                View renderer = (View)field(a, "renderer"), textures = (View)field(a, "texturesBox");
                android.view.ViewGroup column = (android.view.ViewGroup)renderer.getParent();
                require(column.indexOfChild(textures) == column.indexOfChild(renderer) + 1, "texture section immediately follows renderer");
                require(text(renderer, "OpenGL ES " + Renderers.glVersion(gpu.gles)) != null, "on-device OpenGL version in row title");
            });
            Spec.Distribution edition = spec.distributions.get(0);
            final Map<String,String> measured = report;
            java.util.List<Renderers.Status> modes = Renderers.evaluate(c, spec, edition, gpu, false);
            int good = (Integer)field(field(a, "ui"), "good"), red = (Integer)field(field(a, "ui"), "error");
            String allSupported = Texts.t(c, Texts.TEX_ALL_SUPPORTED);
            StringBuilder lines = new StringBuilder();
            String[] greenMode = {null};
            runOnMainSync(() -> {
                for (Renderers.Status status : modes) {
                    Spec.Mode m = status.mode;
                    String title = RendererInfo.title(m.kind, m.title, Texts.t(c, Texts.VK_SYSTEM), gpu.gles, gpu.vulkan, measured);
                    android.view.ViewGroup row = ((View)field(a, "renderer")).findViewWithTag(title);
                    require(row != null, "renderer row " + title);
                    String hint = ((TextView)row.getChildAt(1)).getText().toString();
                    if (!status.available) {
                        require(hint.equals(status.reason) && !row.isEnabled(), "one reason for " + title + ": " + hint);
                        if ("turnip".equals(m.kind) && Probe.vendor(measured, "stock") != Probe.QUALCOMM)
                            require(hint.contains("Adreno"), "hardware precedes SDK for Turnip");
                        if ("panvk".equals(m.kind) && Probe.vendor(measured, "stock") != Probe.ARM)
                            require(hint.contains("Mali"), "hardware precedes SDK for PanVK");
                    } else {
                        require(hint.contains(Texts.t(c, Texts.TEXTURES)), "per-driver texture support for " + title);
                        /* Every format the game needs: one green line; anything else (also not probed): the lists. */
                        Long caps = m.vulkanKind() ? TextureFormats.vulkan(measured, m.driverKey()) : gpu.formats;
                        List<String> needed = spec.formats(edition);
                        boolean all = caps != null && !needed.isEmpty() && TextureFormats.missing(caps, needed).isEmpty();
                        require(all == hint.contains(allSupported), "green line exactly when all formats are supported: " + title + ": " + hint);
                        CharSequence styled = ((TextView)row.getChildAt(1)).getText();
                        if (all) {
                            int from = styled.toString().indexOf(allSupported);
                            android.text.style.ForegroundColorSpan[] spans = styled instanceof android.text.Spanned
                                ? ((android.text.Spanned)styled).getSpans(from, from + allSupported.length(), android.text.style.ForegroundColorSpan.class)
                                : new android.text.style.ForegroundColorSpan[0];
                            require(spans.length == 1 && spans[0].getForegroundColor() == good, "the line is green: " + title);
                            if (greenMode[0] == null && status.verified) greenMode[0] = m.id;
                        }
                        lines.append(title).append(all ? ": all supported (green)" : caps == null ? ": not checked"
                            : ": lacks " + TextureFormats.missing(caps, needed)).append("; ");
                        if (status.verified) {
                            require(row.performClick(), "select " + title);
                            android.view.ViewGroup selected = ((View)field(a, "renderer")).findViewWithTag(title);
                            require(selected.isSelected(), "selected renderer marked " + title);
                            String summary = Texts.t(c, Texts.SELECTED_RENDERER) + ": " + title;
                            TextView header = textView((View)field(a, "texturesBox"), summary);
                            require(header != null, "texture header follows " + title);
                            require(all ? header.getText().toString().contains(allSupported) && header.getCurrentTextColor() == good
                                : !header.getText().toString().contains(allSupported) && (caps == null || header.getCurrentTextColor() == red),
                                "the Textures header for " + title + ": " + header.getText());
                        }
                    }
                }
                Renderers.choose(c, edition, PortHooks.of(c), "gles");
            });
            result.putString("textureLines", lines.toString());
            if (pause > 0) {
                /* For the screenshots: the renderer card and the Textures header, with a green renderer, then OpenGL ES. */
                for (String id : greenMode[0] != null ? new String[]{greenMode[0], "gles"} : new String[]{"gles"}) {
                    runOnMainSync(() -> {
                        Renderers.choose(c, edition, PortHooks.of(c), id);
                        try {
                            Method refresh = LauncherActivity.class.getDeclaredMethod("refresh", int[].class);
                            refresh.setAccessible(true);
                            refresh.invoke(a, (Object)new int[]{Texts.RENDERER, Texts.TEXTURES});
                        } catch (ReflectiveOperationException e) { throw new AssertionError(e); }
                        View renderer = (View)field(a, "renderer");
                        int top = 0;
                        View v = renderer;
                        while (v != null && !(v.getParent() instanceof android.widget.ScrollView)) {
                            top += v.getTop();
                            v = v.getParent() instanceof View ? (View)v.getParent() : null;
                        }
                        if (v != null) ((android.widget.ScrollView)v.getParent()).scrollTo(0, Math.max(0, top - 24));
                    });
                    screen("textures-" + id);
                }
                runOnMainSync(() -> Renderers.choose(c, edition, PortHooks.of(c), "gles"));
            }
            Method redraw = LauncherActivity.class.getDeclaredMethod("refresh", int[].class);
            redraw.setAccessible(true);
            Method reason = LauncherActivity.class.getDeclaredMethod("rendererProblem", Spec.Distribution.class, String.class);
            reason.setAccessible(true);
            runOnMainSync(() -> {
                Hooks.blocked = "gles";
                try {
                    redraw.invoke(a, (Object)new int[]{Texts.RENDERER});
                    View renderer = (View)field(a, "renderer");
                    android.view.ViewGroup row = renderer.findViewWithTag("OpenGL ES " + Renderers.glVersion(gpu.gles));
                    String expected = "Known GPU issue: select another renderer";
                    require(row != null && !row.isEnabled() && expected.contentEquals(((TextView)row.getChildAt(1)).getText()),
                        "game-specific GPU refusal disables the row with one explanation");
                    require(expected.equals(reason.invoke(a, edition, "gles")), "Play uses the same refusal as the row");
                } catch (ReflectiveOperationException error) { throw new AssertionError(error); }
                finally {
                    Hooks.blocked = "";
                    try { redraw.invoke(a, (Object)new int[]{Texts.RENDERER}); }
                    catch (ReflectiveOperationException error) { throw new AssertionError(error); }
                }
            });
            result.putString("rendererHook", "disabled row and launch refusal agree");
            checkArchives(a, result);
            require("0".equals(Launch.option(c, "fps_counter")) && HudField.read(c, "0") == 0, "fresh HUD is off");
            runOnMainSync(() -> {
                View control = text(root, "FPS counter");
                while (!control.isClickable()) control = (View)control.getParent();
                require(control.performClick(), "enable FPS counter");
            });
            require("1".equals(Launch.option(c, "fps_counter")) && HudField.read(c, "1") == 0, "first enable shows FPS alone");
            runOnMainSync(() -> {
                View btn = text(root, Texts.t(c, Texts.HUD_SETTINGS));
                require(btn != null && btn.performClick(), "FPS settings button");
            });
            require(displayed("FPS graph"), "FPS settings displayed");
            sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);
            waitForIdleSync();
            runOnMainSync(() -> {
                android.app.AlertDialog dialog = ((LauncherActivity)a).hudSettings("1");
                android.widget.ListView list = dialog.getListView();
                require(list.getCount() == HudField.values().length && !list.isItemChecked(0), "unselected HUD fields");
                list.performItemClick(list.getChildAt(0), 0, list.getItemIdAtPosition(0));
                dialog.getButton(android.app.AlertDialog.BUTTON_POSITIVE).performClick();
            });
            waitForIdleSync();
            require(HudField.read(c, "1") == HudField.GRAPH.bit, "only graph saved");
            for (HudField field : HudField.values()) {
                if (field == HudField.GRAPH) continue;
                int index = field.ordinal();
                int before = HudField.read(c, "1");
                runOnMainSync(() -> {
                    android.app.AlertDialog dialog = ((LauncherActivity)a).hudSettings("1");
                    android.widget.ListView list = dialog.getListView();
                    require(!list.isItemChecked(index), "initial state for " + field);
                    list.performItemClick(null, index, list.getItemIdAtPosition(index));
                    dialog.getButton(android.app.AlertDialog.BUTTON_POSITIVE).performClick();
                });
                waitForIdleSync();
                require(HudField.read(c, "1") == (before | field.bit), "saved independently: " + field);
            }
            runOnMainSync(() -> {
                View label = text(root, "FPS counter");
                require(label != null, "FPS switch");
                View control = label;
                while (!control.isClickable()) control = (View)control.getParent();
                require(control.performClick(), "change FPS switch");
            });
            require("0".equals(Launch.option(c, "fps_counter")) && HudField.read(c, "0") == HudField.ALL,
                "master switch keeps all selected rows");
            result.putString("hud", "off by default, first enable shows FPS only; " + HudField.values().length + " independent rows and the master switch");
            Spec.Distribution d = spec.distributions.get(0);
            result.putString("textures", checkOffers(c, a, spec, gpu, d, spec.textureFormats, false));
            result.putString("dxt", checkOffers(c, a, spec, gpu, d, TextureFormats.DXT, true));
            for (VulkanDriver imported : VulkanDriver.values()) {
                String kind = imported == VulkanDriver.TURNIP ? "turnip" : "panvk";
                if (TextureFormats.vulkan(report, kind) == null) continue;
                Spec.Mode mode = spec.mode(kind);
                String bundledKey = Probe.key(c);
                imported.install(c, null, new File(c.getApplicationInfo().nativeLibraryDir, mode.driver));
                require(imported.chosen(c) != null && !bundledKey.equals(Probe.key(c)), "external driver selection");
                Probe.start(c, spec);
                long limit = SystemClock.elapsedRealtime() + 30000;
                Map<String,String> external;
                while ((external = Probe.report(c)) == null && SystemClock.elapsedRealtime() < limit) SystemClock.sleep(200);
                require(external != null && report.get(kind + ".api").equals(external.get(kind + ".api"))
                    && report.get(kind + ".device").equals(external.get(kind + ".device"))
                    && TextureFormats.vulkan(report, kind).equals(TextureFormats.vulkan(external, kind)),
                    "imported " + kind + " probe: " + external);
                result.putString("imported", kind + " | " + external.get(kind + ".api") + " | " + external.get(kind + ".formats"));
                imported.reset(c);
            }
            result.putString("gameMode", checkGameModeTip(c, a, spec));
            d.textureFormats = null;
            result.putString("rendererFailure", checkRendererFailure(c, a, spec, gpu, d));
            result.putString("result", "PASS");
            finish(Activity.RESULT_OK, result);
        } catch (Throwable e) {
            result.putString("failure", android.util.Log.getStackTraceString(e));
            finish(Activity.RESULT_CANCELED, result);
        }
    }
}
