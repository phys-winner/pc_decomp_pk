package org.painkiller.port;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.channels.FileLock;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Properties;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * One-time upgrade from a launch whose last recorded build is versionCode 1.
 *
 * The launcher writes files/launcher/launch-painkiller.properties and Launch.recordStart
 * replaces that file before the game draws. PortHooks.migrate runs before that replacement.
 * GameActivity also snapshots the record before Launch.attach, because a direct start with
 * storage still denied skips the hook and then recordStart deletes the only proof.
 *
 * A missing record is a fresh install. A record that cannot be parsed is not treated as fresh.
 * A stamp other than {@code 1:} plus a positive time (including {@code 2:}) is not this upgrade. Once {@code 1:} is stored
 * here, it is tied to the installed build that first observed it.
 *
 * Gamma, brightness and contrast were saved on 0.1 and not applied. Only a clean numeric
 * assignment of those three keys, in the effective loose config, is rewritten to the stock
 * identity (1 / 0.5 / 0.5), and only before this build has presented a frame. The previous
 * tokens are kept in the marker. Only the profile actually started is rewritten, once.
 * A config that is not a loose file is reset in memory for processes
 * that have not yet presented a frame, via Loader.lua, and a file that appears afterwards
 * is not rewritten.
 */
public final class UpgradeMigration {
    public static final String MARKER_NAME = "painkiller-upgrade-v01.properties";
    static final String LAUNCH_NAME = "launch-painkiller.properties";
    /** Same bound as the native resolution rewrite. Larger files are not configs we understand. */
    static final int MAX_CONFIG_BYTES = 1024 * 1024;
    /** 1-based ids shared with Port.lua: en, ru, cs, fr, de, it, pl, es. */
    static final String[] LANGUAGE_CODES = {"en", "ru", "cs", "fr", "de", "it", "pl", "es"};
    private static final Charset LATIN1 = StandardCharsets.ISO_8859_1;
    private static final int WINDOW_UNKNOWN = 0, WINDOW_OPEN = 1, WINDOW_CLOSED = 2;
    private static final Pattern COLOR_LINE = Pattern.compile(
        "^[ \\t]*Cfg\\.(Gamma|Brightness|Contrast)(?![A-Za-z0-9_])[ \\t]*=[ \\t]*([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]?\\d+)?)[ \\t]*$");
    private static final Pattern COLOR_ASSIGN = Pattern.compile(
        "^[ \\t]*Cfg\\.(Gamma|Brightness|Contrast)(?![A-Za-z0-9_])[ \\t]*=");
    private static final Pattern LANGUAGE_LINE = Pattern.compile(
        "^[ \\t]*Cfg\\.Language(?![A-Za-z0-9_])[ \\t]*=[ \\t]*[\"']([A-Za-z]+)[\"'][ \\t]*$");
    private static final Pattern LANGUAGE_ASSIGN = Pattern.compile(
        "^[ \\t]*Cfg\\.Language(?![A-Za-z0-9_])[ \\t]*=");

    private UpgradeMigration() { }

    public interface LanguageSink {
        /** Persist the launcher option. True only when the saved choice is now this code. */
        boolean adopt(String code);
    }

    public static final class Outcome {
        public final String status;
        public final String adopted;
        public final boolean memoryReset;
        public final boolean configChanged;

        Outcome(String status, String adopted, boolean memoryReset, boolean configChanged) {
            this.status = status;
            this.adopted = adopted;
            this.memoryReset = memoryReset;
            this.configChanged = configChanged;
        }
    }

    public static String codeForId(int id) {
        return id > 0 && id <= LANGUAGE_CODES.length ? LANGUAGE_CODES[id - 1] : null;
    }

    public static String codeForConfigLanguage(String name) {
        if (name == null) return null;
        switch (name.toLowerCase(Locale.ROOT)) {
        case "english": return "en";
        case "russian": return "ru";
        case "czech": return "cs";
        case "french": return "fr";
        case "german": return "de";
        case "italian": return "it";
        case "polish": return "pl";
        case "spanish": return "es";
        default: return null;
        }
    }

    /** Record build=1 before recordStart, without reading the game config. */
    public static Outcome note(File filesDir, String currentBuild) {
        return run(filesDir, null, null, currentBuild, false, false, true, null, false, null);
    }

    /**
     * @param readConfig false skips the game files (no storage yet, or note-only)
     * @param authoritative true only for the paths the coming native start will use
     * @param savedKnown false when the launcher choice could not be read; language is not adopted
     * @param savedOption the explicit launcher choice, including "system"; null if never saved
     * @param legacyHolds a valid old in-game id is still waiting to be copied and must win
     */
    public static Outcome run(File filesDir, File gameDir, File userdataDir, String currentBuild,
        boolean readConfig, boolean authoritative, boolean savedKnown, String savedOption,
        boolean legacyHolds, LanguageSink sink) {
        if (filesDir == null) return new Outcome("marker-unwritable", null, false, false);
        File lockFile = new File(filesDir, MARKER_NAME + ".lock");
        try {
            if (!filesDir.isDirectory() && !filesDir.mkdirs()) return new Outcome("marker-unwritable", null, false, false);
            try (RandomAccessFile lockChannel = new RandomAccessFile(lockFile, "rw");
                 FileLock ignored = lockChannel.getChannel().lock()) {
                return locked(filesDir, gameDir, userdataDir, currentBuild == null ? "" : currentBuild, readConfig,
                    authoritative, savedKnown, savedOption, legacyHolds, sink);
            }
        } catch (IOException | RuntimeException e) {
            return new Outcome("marker-unwritable", null, false, false);
        }
    }

    private static Outcome locked(File filesDir, File gameDir, File userdataDir, String currentBuild,
        boolean readConfig, boolean authoritative, boolean savedKnown, String savedOption,
        boolean legacyHolds, LanguageSink sink) {
        File markerFile = new File(filesDir, MARKER_NAME);
        Properties marker = readProperties(markerFile);
        if (marker == null) marker = new Properties();
        File launchFile = new File(new File(filesDir, "launcher"), LAUNCH_NAME);
        boolean launchExists = launchFile.isFile();
        Properties launch = launchExists ? readProperties(launchFile) : new Properties();
        String launchBuild = launch == null ? null : trim(launch.getProperty("build"));
        String source = marker.getProperty("sourceBuild", "");
        if (isV01(source) && isV01(launchBuild) && !source.equals(launchBuild)) {
            // A later downgrade and launch of 0.1 is a new, independently proven upgrade.
            marker = new Properties();
            source = "";
        }
        if (!isV01(source)) {
            if (!launchExists) return new Outcome("not-upgrade", null, false, false);
            if (launch == null) return new Outcome("launch-unreadable", null, false, false);
            if (!isVersionStamp(launchBuild)) return new Outcome("malformed", null, false, false);
            if (!isV01(launchBuild)) return new Outcome("not-upgrade", null, false, false);
            marker.setProperty("sourceBuild", launchBuild);
            marker.setProperty("gamma", "pending");
            marker.setProperty("language", "pending");
            source = launchBuild;
        }
        String target = marker.getProperty("targetBuild", "");
        if (target.isEmpty() && source.equals(launchBuild) && isVersionStamp(currentBuild) && !isV01(currentBuild)) {
            target = currentBuild;
            marker.setProperty("targetBuild", target);
        }

        String gammaState = marker.getProperty("gamma", "pending");
        String languageState = marker.getProperty("language", "pending");
        int win = window(launch, launchExists, currentBuild, source, target);
        if (!readConfig || !authoritative) {
            if (!settledGamma(gammaState) && win == WINDOW_CLOSED) {
                marker.setProperty("gamma", "missed");
                settleUntrustedLanguage(marker, savedKnown, savedOption, legacyHolds);
                return finish(markerFile, marker, "missed", null, false, false);
            }
            if (settledGamma(gammaState) && settledLanguage(languageState))
                return new Outcome("done", null, false, false);
            return finish(markerFile, marker, "noted", null, false, false);
        }
        if ("missed".equals(gammaState) && settledLanguage(languageState))
            return new Outcome("done", null, false, false);

        File config = effectiveConfig(gameDir, userdataDir);
        boolean changed = false;
        boolean kept = false;
        boolean completedNow = false;
        Rewrite trusted = null;

        boolean memorySeen = "1".equals(marker.getProperty("memorySeen"));
        if (memorySeen && config != null && !"done".equals(gammaState) && !"missed".equals(gammaState)) {
            gammaState = "done";
            marker.setProperty("gamma", gammaState);
            kept = true;
            settleUntrustedLanguage(marker, savedKnown, savedOption, legacyHolds);
            languageState = marker.getProperty("language", languageState);
        } else if (!memorySeen && !"missed".equals(gammaState) && config == null && !"done".equals(gammaState)) {
            if (win == WINDOW_OPEN && authoritative) {
                gammaState = "memory";
                marker.setProperty("gamma", gammaState);
                marker.setProperty("memorySeen", "1");
                marker.setProperty("memoryGame", pathOf(gameDir));
                marker.setProperty("memoryUserdata", pathOf(userdataDir));
            } else if (win == WINDOW_CLOSED) {
                gammaState = "missed";
                marker.setProperty("gamma", gammaState);
                settleUntrustedLanguage(marker, savedKnown, savedOption, legacyHolds);
                languageState = marker.getProperty("language", languageState);
            }
        } else if (!memorySeen && !"missed".equals(gammaState) && !"done".equals(gammaState) && config != null) {
            if (win == WINDOW_OPEN) {
                Apply apply = applyRewrite(markerFile, marker, config);
                if (apply.failed) return new Outcome(apply.failStatus, null, false, false);
                trusted = apply.trusted;
                changed = apply.changed;
                gammaState = "done";
                completedNow = true;
            } else if (win == WINDOW_CLOSED && !"done".equals(gammaState)) {
                gammaState = "missed";
                marker.setProperty("gamma", gammaState);
                settleUntrustedLanguage(marker, savedKnown, savedOption, legacyHolds);
                languageState = marker.getProperty("language", languageState);
            }
        }

        if ("done".equals(gammaState) && config != null && !alreadyApplied(marker, config)) {
            // Never adopt or reset an unrelated profile after this upgrade has settled.
            settleUntrustedLanguage(marker, savedKnown, savedOption, legacyHolds);
            languageState = marker.getProperty("language", languageState);
        }

        String adopted = null;
        if (!settledLanguage(languageState)) {
            String explicit = explicitLanguage(savedKnown, savedOption, legacyHolds);
            if (explicit != null) {
                languageState = explicit;
                marker.setProperty("language", languageState);
            } else if (authoritative) {
                String token = null;
                if (trusted != null) {
                    token = trusted.languageInvalid ? "invalid" : tokenOrAbsent(trusted.language);
                    marker.setProperty("adoptPath", config.getAbsolutePath());
                    marker.setProperty("adoptToken", token);
                } else if (config != null) {
                    token = tokenForPath(marker, config);
                    if (token == null && win == WINDOW_OPEN) {
                        Rewrite read = rewriteConfig(config);
                        if ("ok".equals(read.status)) {
                            token = read.languageInvalid ? "invalid" : tokenOrAbsent(read.language);
                            marker.setProperty("adoptPath", config.getAbsolutePath());
                            marker.setProperty("adoptToken", token);
                        }
                    }
                }
                if (token != null) {
                    adopted = adoptToken(marker, token, sink);
                    languageState = marker.getProperty("language", "pending");
                } else if (win == WINDOW_CLOSED) {
                    languageState = "skip-late";
                    marker.setProperty("language", languageState);
                }
            }
        }

        boolean memoryReset = authoritative && win == WINDOW_OPEN && config == null
            && "memory".equals(gammaState) && pathOf(gameDir).equals(marker.getProperty("memoryGame"))
            && pathOf(userdataDir).equals(marker.getProperty("memoryUserdata"));
        String status;
        if (changed || completedNow || adopted != null) status = "applied";
        else if ("memory".equals(gammaState)) status = "memory";
        else if ("missed".equals(gammaState)) status = "missed";
        else if (kept) status = "kept";
        else if ("pending".equals(gammaState) && win == WINDOW_UNKNOWN) status = "pending-window";
        else if (!settledGamma(gammaState)) status = "pending-config";
        else status = "done";
        return finish(markerFile, marker, status, adopted, memoryReset, changed);
    }

    /** skip-explicit or skip-legacy, or null when the config may still supply the language. */
    private static String explicitLanguage(boolean savedKnown, String savedOption, boolean legacyHolds) {
        if (!savedKnown || savedOption != null) return "skip-explicit";
        if (legacyHolds) return "skip-legacy";
        return null;
    }

    /** The file showed up after an in-memory reset, or this build already presented a frame. */
    private static void settleUntrustedLanguage(Properties marker, boolean savedKnown, String savedOption,
        boolean legacyHolds) {
        if (settledLanguage(marker.getProperty("language", "pending"))) return;
        String explicit = explicitLanguage(savedKnown, savedOption, legacyHolds);
        marker.setProperty("language", explicit != null ? explicit : "skip-late");
    }

    private static String tokenForPath(Properties marker, File config) {
        String path = config.getAbsolutePath();
        if (path.equalsIgnoreCase(marker.getProperty("languagePath", ""))) return marker.getProperty("legacyLanguage");
        if (path.equalsIgnoreCase(marker.getProperty("extraConfigPath", ""))) return marker.getProperty("extraLegacyLanguage");
        if (path.equalsIgnoreCase(marker.getProperty("adoptPath", ""))) return marker.getProperty("adoptToken");
        return null;
    }

    /** Adopts a supported config language, or records why it will not. Returns the code actually saved. */
    private static String adoptToken(Properties marker, String token, LanguageSink sink) {
        if (token == null || "absent".equals(token)) {
            marker.setProperty("language", "skip-absent");
            return null;
        }
        if ("invalid".equals(token)) {
            marker.setProperty("language", "skip-invalid");
            return null;
        }
        String code = codeForConfigLanguage(token);
        if (code == null) {
            marker.setProperty("language", "skip-invalid");
            return null;
        }
        boolean ok = false;
        if (sink != null) {
            try {
                ok = sink.adopt(code);
            } catch (RuntimeException ignored) {
                ok = false;
            }
        }
        if (!ok) return null;
        marker.setProperty("language", "adopted");
        marker.setProperty("adopted", code);
        return code;
    }

    private static Outcome finish(File markerFile, Properties marker, String status, String adopted,
        boolean memoryReset, boolean changed) {
        if (!writeMarker(markerFile, marker)) return new Outcome("marker-unwritable", adopted, memoryReset, changed);
        return new Outcome(status, adopted, memoryReset, changed);
    }

    private static String trim(String value) { return value == null ? null : value.trim(); }

    private static String pathOf(File file) { return file == null ? "" : file.getAbsolutePath(); }

    private static boolean settledGamma(String state) {
        return "done".equals(state) || "missed".equals(state);
    }

    private static boolean settledLanguage(String state) {
        return state != null && !"pending".equals(state);
    }

    private static void rememberTokens(Properties marker, File config, Rewrite rewrite) {
        if (marker.getProperty("legacyGamma") == null) marker.setProperty("legacyGamma", tokenOrAbsent(rewrite.gamma));
        if (marker.getProperty("legacyBrightness") == null) marker.setProperty("legacyBrightness", tokenOrAbsent(rewrite.brightness));
        if (marker.getProperty("legacyContrast") == null) marker.setProperty("legacyContrast", tokenOrAbsent(rewrite.contrast));
        if (marker.getProperty("legacyLanguage") == null) {
            marker.setProperty("legacyLanguage", rewrite.languageInvalid ? "invalid" : tokenOrAbsent(rewrite.language));
            marker.setProperty("languagePath", config.getAbsolutePath());
        }
    }

    private static void rememberExtra(Properties marker, File config, Rewrite rewrite) {
        String path = config.getAbsolutePath();
        if (path.equalsIgnoreCase(marker.getProperty("configPath", ""))) return;
        if (path.equalsIgnoreCase(marker.getProperty("languagePath", ""))) return;
        if (marker.getProperty("extraLegacyGamma") != null) return;
        marker.setProperty("extraConfigPath", path);
        marker.setProperty("extraLegacyGamma", tokenOrAbsent(rewrite.gamma));
        marker.setProperty("extraLegacyBrightness", tokenOrAbsent(rewrite.brightness));
        marker.setProperty("extraLegacyContrast", tokenOrAbsent(rewrite.contrast));
        marker.setProperty("extraLegacyLanguage", rewrite.languageInvalid ? "invalid" : tokenOrAbsent(rewrite.language));
    }

    private static String tokenOrAbsent(String token) { return token == null ? "absent" : token; }

    private static boolean alreadyApplied(Properties marker, File config) {
        String path = config.getAbsolutePath();
        String list = marker.getProperty("resetPaths", "");
        if (list.isEmpty()) return false;
        for (String item : list.split("\n")) if (path.equalsIgnoreCase(item)) return true;
        return false;
    }

    private static void markApplied(Properties marker, File config) {
        String path = config.getAbsolutePath();
        marker.setProperty("configPath", path);
        if (alreadyApplied(marker, config)) return;
        String list = marker.getProperty("resetPaths", "");
        marker.setProperty("resetPaths", list.isEmpty() ? path : list + "\n" + path);
    }

    static boolean isV01(String build) {
        if (build == null) return false;
        int colon = build.indexOf(':');
        if (colon <= 0 || colon != build.lastIndexOf(':')) return false;
        if (!"1".equals(build.substring(0, colon))) return false;
        return positiveStamp(build.substring(colon + 1));
    }

    private static boolean isVersionStamp(String build) {
        if (build == null) return false;
        int colon = build.indexOf(':');
        if (colon <= 0 || colon != build.lastIndexOf(':')) return false;
        String version = build.substring(0, colon);
        if (!version.matches("[1-9]\\d{0,18}")) return false;
        return positiveStamp(build.substring(colon + 1));
    }

    private static boolean positiveStamp(String text) {
        if (!text.matches("[1-9]\\d{0,18}")) return false;
        try {
            return Long.parseLong(text) > 0;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    /** Open while this build has not presented a frame. Unknown is not treated as open. */
    private static int window(Properties launch, boolean launchExists, String currentBuild, String source, String target) {
        if (!launchExists || launch == null) return WINDOW_UNKNOWN;
        String observed = trim(launch.getProperty("build"));
        if (target == null || target.isEmpty())
            return source.equals(observed) ? WINDOW_OPEN : WINDOW_UNKNOWN;
        if (currentBuild == null || currentBuild.isEmpty()) return WINDOW_UNKNOWN;
        if (!target.equals(currentBuild)) return WINDOW_CLOSED;
        if (source.equals(observed)) return WINDOW_OPEN;
        if (!target.equals(observed)) return WINDOW_CLOSED;
        return "1".equals(trim(launch.getProperty("reached"))) ? WINDOW_CLOSED : WINDOW_OPEN;
    }

    /** Null when the file exists but cannot be parsed. Empty properties when it is absent. */
    private static Properties readProperties(File file) {
        if (file == null || !file.exists()) return new Properties();
        Properties values = new Properties();
        try (FileInputStream in = new FileInputStream(file)) {
            values.load(in);
            return values;
        } catch (IOException | IllegalArgumentException e) {
            return null;
        }
    }

    private static boolean writeMarker(File file, Properties values) {
        File dir = file.getParentFile();
        File tmp = new File(dir, file.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            values.store(out, "painkiller 0.1 upgrade");
            out.getFD().sync();
        } catch (IOException e) {
            tmp.delete();
            return false;
        }
        try {
            Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            return true;
        } catch (IOException atomic) {
            try {
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
                return true;
            } catch (IOException e) {
                tmp.delete();
                return false;
            }
        }
    }

    /** Overlay wins, matching the host file layer. An existing overlay is not merged with the installation file. */
    static File effectiveConfig(File gameDir, File userdataDir) {
        File overlay = resolveFile(userdataDir, "overlay", "Bin", "config.ini");
        if (overlay != null) return overlay;
        return resolveFile(gameDir, "Bin", "config.ini");
    }

    static File resolveFile(File root, String... parts) {
        if (root == null) return null;
        File at = root;
        for (int i = 0; i < parts.length; i++) {
            if (!at.isDirectory()) return null;
            File next = child(at, parts[i]);
            if (next == null) return null;
            at = next;
        }
        return at.isFile() ? at : null;
    }

    private static File child(File dir, String name) {
        File exact = new File(dir, name);
        if (exact.exists()) return exact;
        File[] children = dir.listFiles();
        if (children == null) return null;
        for (File child : children) if (child.getName().equalsIgnoreCase(name)) return child;
        return null;
    }

    private static final class Apply {
        boolean failed;
        String failStatus;
        boolean changed;
        Rewrite trusted;
    }

    private static Apply applyRewrite(File markerFile, Properties marker, File config) {
        Apply apply = new Apply();
        Rewrite trusted = rewriteConfig(config);
        if (!"ok".equals(trusted.status)) {
            writeMarker(markerFile, marker);
            apply.failed = true;
            apply.failStatus = "unsafe".equals(trusted.status) ? "pending-unsafe" : "pending-config";
            return apply;
        }
        if (marker.getProperty("legacyGamma") == null || marker.getProperty("configPath") == null)
            rememberTokens(marker, config, trusted);
        else rememberExtra(marker, config, trusted);
        marker.setProperty("trustedLanguage", "1");
        if (!writeMarker(markerFile, marker)) {
            apply.failed = true;
            apply.failStatus = "marker-unwritable";
            return apply;
        }
        if (trusted.changed && !replaceContents(config, trusted.bytes)) {
            apply.failed = true;
            apply.failStatus = "pending-config";
            return apply;
        }
        marker.setProperty("gamma", "done");
        markApplied(marker, config);
        apply.trusted = trusted;
        apply.changed = trusted.changed;
        return apply;
    }

    static final class Rewrite {
        final String status;
        final byte[] bytes;
        final boolean changed;
        final String gamma, brightness, contrast, language;
        final boolean languageInvalid;

        Rewrite(String status, byte[] bytes, boolean changed, String gamma, String brightness, String contrast,
            String language, boolean languageInvalid) {
            this.status = status;
            this.bytes = bytes;
            this.changed = changed;
            this.gamma = gamma;
            this.brightness = brightness;
            this.contrast = contrast;
            this.language = language;
            this.languageInvalid = languageInvalid;
        }

        static Rewrite fail(String status) { return new Rewrite(status, null, false, null, null, null, null, false); }
    }

    static Rewrite rewriteConfig(File file) {
        long length = file.length();
        if (length < 0 || length > MAX_CONFIG_BYTES) return Rewrite.fail("unsafe");
        byte[] data = new byte[(int) length];
        try (FileInputStream in = new FileInputStream(file)) {
            int off = 0;
            while (off < data.length) {
                int n = in.read(data, off, data.length - off);
                if (n < 0) return Rewrite.fail("unreadable");
                off += n;
            }
        } catch (IOException e) {
            return Rewrite.fail("unreadable");
        }
        return rewriteBytes(data);
    }

    static Rewrite rewriteBytes(byte[] data) {
        if (data.length > MAX_CONFIG_BYTES) return Rewrite.fail("unsafe");
        List<Line> lines = split(data);
        boolean unsafe = false;
        boolean changed = false;
        String gamma = null, brightness = null, contrast = null;
        String language = null;
        boolean languageInvalid = false;
        boolean sawLanguage = false;
        for (Line line : lines) {
            Matcher color = COLOR_LINE.matcher(line.text);
            if (color.matches()) {
                String key = color.group(1);
                String token = color.group(2);
                double value;
                try {
                    value = Double.parseDouble(token);
                } catch (NumberFormatException e) {
                    unsafe = true;
                    continue;
                }
                if (Double.isNaN(value) || Double.isInfinite(value)) {
                    unsafe = true;
                    continue;
                }
                if ("Gamma".equals(key)) gamma = token;
                else if ("Brightness".equals(key)) brightness = token;
                else contrast = token;
                if (!identity(key, value)) {
                    line.replacement = color.group(0).substring(0, color.start(2)) + canonical(key)
                        + color.group(0).substring(color.end(2));
                    changed = true;
                }
            } else if (COLOR_ASSIGN.matcher(line.text).find()) {
                unsafe = true;
            }
            Matcher lang = LANGUAGE_LINE.matcher(line.text);
            if (lang.matches()) {
                sawLanguage = true;
                languageInvalid = false;
                language = lang.group(1);
            } else if (LANGUAGE_ASSIGN.matcher(line.text).find()) {
                sawLanguage = true;
                languageInvalid = true;
                language = null;
            }
        }
        if (unsafe) return Rewrite.fail("unsafe");
        byte[] out = changed ? join(lines) : data;
        return new Rewrite("ok", out, changed, gamma, brightness, contrast, sawLanguage ? language : null, languageInvalid);
    }

    private static boolean identity(String key, double value) {
        if ("Gamma".equals(key)) return value == 1.0;
        return value == 0.5;
    }

    private static String canonical(String key) {
        return "Gamma".equals(key) ? "1" : "0.5";
    }

    private static final class Line {
        final String text;
        final String ending;
        String replacement;

        Line(String text, String ending) {
            this.text = text;
            this.ending = ending;
        }
    }

    private static List<Line> split(byte[] data) {
        List<Line> lines = new ArrayList<Line>();
        int i = 0;
        while (i < data.length) {
            int start = i;
            while (i < data.length && data[i] != '\n' && data[i] != '\r') i++;
            String text = new String(data, start, i - start, LATIN1);
            String ending = "";
            if (i < data.length) {
                if (data[i] == '\r' && i + 1 < data.length && data[i + 1] == '\n') {
                    ending = "\r\n";
                    i += 2;
                } else if (data[i] == '\n') {
                    ending = "\n";
                    i++;
                } else {
                    ending = "\r";
                    i++;
                }
            }
            lines.add(new Line(text, ending));
        }
        if (data.length == 0) lines.add(new Line("", ""));
        return lines;
    }

    private static byte[] join(List<Line> lines) {
        StringBuilder out = new StringBuilder();
        for (Line line : lines) out.append(line.replacement != null ? line.replacement : line.text).append(line.ending);
        return out.toString().getBytes(LATIN1);
    }

    private static boolean replaceContents(File dest, byte[] bytes) {
        File tmp = new File(dest.getParentFile(), dest.getName() + ".pk-upgrade");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(bytes);
            out.getFD().sync();
        } catch (IOException e) {
            tmp.delete();
            return false;
        }
        try {
            Files.move(tmp.toPath(), dest.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            return true;
        } catch (IOException atomic) {
            try {
                Files.move(tmp.toPath(), dest.toPath(), StandardCopyOption.REPLACE_EXISTING);
                return true;
            } catch (IOException e) {
                tmp.delete();
                return false;
            }
        }
    }
}
