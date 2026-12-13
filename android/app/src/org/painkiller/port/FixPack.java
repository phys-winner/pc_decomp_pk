package org.painkiller.port;

import android.content.Context;
import android.content.res.AssetManager;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Randomguy7's Painkiller Fix Compilation v4.4 (ModDB), carried by the APK: tools/build_apk.py packs
 * the files config/fix-compilation.json lists as assets/fixes/<part>/Data/... This class copies the
 * parts the launcher options choose into the app's files, once per APK and choice; the game reads
 * that folder as a read-only layer over its installation (files.c, PK_MODS).
 *
 * - "fixes" (on by default): self-contained fixes that leave the balance alone, from the
 *   compilation's unofficial patch 1.65 (Painkiller-Ivan and others): crash guards (CAiBrain,
 *   HellAngel_V3), monster states after freezing and spawning, the flamethrower's pickup sound, the
 *   texts of every language; the Giant model without the stray ray, the correct big image of the
 *   Rebirth card, and the menu music paused under the videos.
 * - "gameplay" (off by default): every script and level file the unofficial patch 1.65 changes or
 *   adds: item and monster positions, levels, Tarot cards, weapons, statistics. The game's own packs
 *   stay in place, so whatever the patch leaves out (the C6L8 Galleon level) remains.
 */
final class FixPack {
    static final String ASSETS = "fixes";

    private FixPack() { }

    /** What the layer holds for a choice: "fixes", "gameplay", "fixes+gameplay" or "". */
    static String choice(boolean fixes, boolean gameplay) {
        return fixes && gameplay ? "fixes+gameplay" : fixes ? "fixes" : gameplay ? "gameplay" : "";
    }

    /** True when this APK carries the compilation's files. */
    static boolean present(Context context) {
        try {
            String[] parts = context.getAssets().list(ASSETS);
            return parts != null && parts.length > 0;
        } catch (IOException e) {
            return false;
        }
    }

    /** The prepared layer for the choice, copied out of the APK on the first use of this APK; blocking. */
    static synchronized File prepare(Context context, boolean fixes, boolean gameplay) throws IOException {
        String choice = choice(fixes, gameplay);
        long build;
        try {
            build = context.getPackageManager().getPackageInfo(context.getPackageName(), 0).lastUpdateTime;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            throw new IOException(e);
        }
        File base = new File(context.getFilesDir(), "fixes");
        File folder = new File(base, choice + "-" + build);
        File done = new File(folder, ".done");
        if (done.isFile()) return folder;
        File[] old = base.listFiles();
        if (old != null) for (File f : old) {
            // A slower preparation of another choice must retain this build's completed layers.
            if (!f.getName().endsWith("-" + build) || f.equals(folder)) delete(f);
        }
        if (!folder.mkdirs() && !folder.isDirectory()) throw new IOException("cannot create " + folder);
        AssetManager assets = context.getAssets();
        try {
            if (fixes) copyTree(assets, ASSETS + "/fixes", folder);
            if (gameplay) copyTree(assets, ASSETS + "/gameplay", folder);
        } catch (IOException | RuntimeException e) {
            delete(folder);
            throw e instanceof IOException ? (IOException) e : new IOException(e);
        }
        if (!done.createNewFile() && !done.isFile()) throw new IOException("cannot finish " + folder);
        return folder;
    }

    static java.util.Set<String> paths(Context context, boolean fixes, boolean gameplay) throws IOException {
        java.util.Set<String> out = new java.util.HashSet<>();
        if (fixes) paths(context.getAssets(), ASSETS + "/fixes", "", out);
        if (gameplay) paths(context.getAssets(), ASSETS + "/gameplay", "", out);
        return out;
    }

    private static void paths(AssetManager assets, String asset, String relative,
                              java.util.Set<String> out) throws IOException {
        String[] children = assets.list(asset);
        if (children == null) throw new IOException("cannot list " + asset);
        if (children.length == 0) { out.add(relative); return; }
        for (String child : children)
            paths(assets, asset + "/" + child, relative.isEmpty() ? child : relative + "/" + child, out);
    }

    /** Copies an asset folder's tree (a name without children is a file). */
    private static void copyTree(AssetManager assets, String path, File target) throws IOException {
        String[] children = assets.list(path);
        if (children == null || children.length == 0) {
            File parent = target.getParentFile();
            if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("cannot create " + parent);
            try (InputStream in = assets.open(path); OutputStream out = new FileOutputStream(target)) {
                byte[] buffer = new byte[1 << 16];
                for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
            }
            return;
        }
        for (String child : children) copyTree(assets, path + "/" + child, new File(target, child));
    }

    private static void delete(File file) {
        File[] items = file.listFiles();
        if (items != null) for (File item : items) delete(item);
        //noinspection ResultOfMethodCallIgnored
        file.delete();
    }
}
