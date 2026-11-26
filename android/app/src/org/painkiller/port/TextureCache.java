package org.painkiller.port;

import java.io.File;
import java.util.ArrayList;
import org.painkiller.port.launcher.TextureBackend;

/** The launcher's texture card (port.json "textures.backend") over the port's converter
 *  (android/texconv, libpktex.so): every DXT1/DXT3/DXT5 DDS file of the game's Data archives is
 *  re-encoded once into ETC2 or ASTC 4x4, with its mip chain and cube faces, and filed by a hash of
 *  the original file in pk-textures.pktc under the launcher's cache root. Both native renderers
 *  (android/render/pkr_texcache.c) upload those blocks when the selected driver lacks DXT; a driver
 *  with DXT gets the originals. The game's archives are only read; undo deletes the cache file.
 *
 *  Selective (TextureBackend.selective): the renderers decide per file and per DXT format (pkr_texcache.c:
 *  the cache only for a format the selected driver lacks, the original blocks otherwise, the decoder for a
 *  file missing from the cache), so the launcher converts only the formats the selected renderer lacks; a
 *  later conversion of other formats into a cache of the same target format extends it in place, and scan
 *  reports the formats the cache covers (pktc_header.source_formats). */
public final class TextureCache implements TextureBackend {
    private static native long[] nativeScan(String game, String cache, String index, int archiveFd);
    private static native int nativeConvert(String game, String cache, int format, int threads, int sources, String index, int archiveFd);

    @Override public boolean selective() { return true; }

    /** pktc.h bit PKTC_SRC_* of the TextureFormats names the game uses. */
    static int sourceBits(java.util.List<String> sources) {
        if (sources == null) return 0;
        int bits = 0;
        for (String name : sources) {
            if ("DXT1".equals(name)) bits |= 1 << 1;
            else if ("DXT3".equals(name) || "DXT2".equals(name)) bits |= 1 << 3;
            else if ("DXT5".equals(name) || "DXT4".equals(name)) bits |= 1 << 5;
        }
        return bits;
    }

    static java.util.List<String> sourceNames(long bits) {
        java.util.List<String> names = new ArrayList<>();
        if ((bits & (1L << 1)) != 0) names.add("DXT1");
        if ((bits & (1L << 3)) != 0) names.add("DXT3");
        if ((bits & (1L << 5)) != 0) names.add("DXT5");
        return names;
    }
    private static native int nativeRemove(String cache);
    private static native void nativeCancel();
    private static native long[] nativeProgress();
    private static native String nativeMessage();

    private static Boolean loaded;
    private static final Object operation = new Object();
    private volatile String message = "";
    private volatile boolean running;

    private static synchronized boolean available() {
        if (loaded == null) {
            try {
                System.loadLibrary("pktex");
                loaded = true;
            } catch (Throwable e) {
                android.util.Log.w("painkiller", "textures: no converter: " + e);
                loaded = false;
            }
        }
        return loaded;
    }

    @Override public Scan scan(File game) { return scan(game, game, null, -1); }

    @Override public Scan scan(File game, File cache, File index, int archiveFd) {
        Scan scan = new Scan();
        if (!available()) {
            scan.failure = "libpktex.so";
            return scan;
        }
        long[] v;
        synchronized (operation) {
            v = nativeScan(game.getAbsolutePath(), cache.getAbsolutePath(), index == null ? null : index.getAbsolutePath(), archiveFd);
            if (v == null || v.length < 10) scan.failure = nativeMessage();
        }
        if (v == null || v.length < 10) return scan;
        scan.textures = v[0];
        scan.bytes = v[1];
        boolean stale = v[6] != 0;
        scan.converted = stale ? 0 : (int) v[2] == ASTC ? ASTC : (int) v[2] == ETC2 ? ETC2 : 0;
        scan.convertedTextures = stale ? 0 : v[3];
        scan.convertedBytes = stale ? 0 : v[4];
        scan.unreadableArchive = v[8] != 0;
        scan.formats = sourceNames(v[5]);
        if (scan.converted != 0 && v.length >= 11) scan.convertedFormats = sourceNames(v[10]);
        return scan;
    }

    /** Blocking, on the base's work thread: 0 done, 1 failed (message() says why), 2 stopped. */
    @Override public int convert(File game, int format, int threads) { return convert(game, game, format, threads, null, -1); }

    @Override public int convert(File game, File cache, int format, int threads, File index, int archiveFd) {
        return convert(game, cache, format, threads, index, archiveFd, null);
    }

    /** sources: the TextureFormats names to convert (null: all). */
    @Override public int convert(File game, File cache, int format, int threads, File index, int archiveFd,
                                 java.util.List<String> sources) {
        if (format != ETC2 && format != ASTC) {
            message = "Unknown texture format";
            return 1;
        }
        int bits = sourceBits(sources);
        if (sources != null && bits == 0) {
            message = "No DXT format among " + sources;
            return 1;
        }
        return run(game, cache, format, threads, bits, index, archiveFd);
    }

    @Override public int undo(File game) { return undo(game, game); }
    @Override public int undo(File game, File cache) { return run(game, cache, 0, 0, 0, null, -1); }

    private int run(File game, File cache, int format, int threads, int sources, File index, int archiveFd) {
        message = "";
        if (!available()) {
            message = "libpktex.so";
            return 1;
        }
        int result;
        synchronized (operation) {
            running = true;
            try {
                result = format == 0 ? nativeRemove(cache.getAbsolutePath())
                    : nativeConvert(game.getAbsolutePath(), cache.getAbsolutePath(), format, Math.max(1, threads), sources,
                        index == null ? null : index.getAbsolutePath(), archiveFd);
                if (result != 0 && result != 1) message = nativeMessage();
            } finally {
                running = false;
            }
        }
        if (result == 1) return 2;
        return result == 0 ? 0 : 1;
    }

    @Override public void cancel() { if (available()) nativeCancel(); }

    @Override public long[] progress() {
        if (!running || !available()) return null;
        long[] p = nativeProgress();
        return p == null || p.length < 4 ? null : p;
    }

    @Override public String message() { return message; }
}
