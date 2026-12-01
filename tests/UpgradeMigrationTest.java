package org.painkiller.port;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Properties;

/** Host lifecycle checks for the real UpgradeMigration class. Java 8. */
public final class UpgradeMigrationTest {
    private static final String CURRENT = "2:1800000000000";
    /** The shape of mali-gamma/original/v01-launch.properties: reached=1 must not close this build's window. */
    private static final String V01 = "#Mon Nov 30 22:18:34 GMT+03:00 2026\n"
        + "started=1\n"
        + "pid=15085\n"
        + "reachedTime=1796066314712\n"
        + "reached=1\n"
        + "renderer=vulkan\n"
        + "process=org.painkiller.port\n"
        + "time=1796066312894\n"
        + "build=1\\:1796066072776\n";
    private static int checks;

    public static void main(String[] args) throws Exception {
        codes();
        parser();
        exactOverlay();
        directStartAfterRecord();
        launcherPassThenGamePass();
        selectedProfileOnly();
        missedAfterFrame();
        alreadyAppliedSurvivesLaterEdit();
        secondProfileBeforeFrame();
        secondProfileAfterFrame();
        secondProfileAfterReinstall();
        failedMigrationAfterFrame();
        version2();
        freshInstall();
        malformed();
        unreadableLaunch();
        explicitChoices();
        legacyHolds();
        unknownLanguage();
        absentLanguage();
        identityBytes();
        partialGamma();
        scientificAndDot();
        unsafeAssignment();
        oversize();
        memoryThenFile();
        memoryFlagRepeats();
        emptyOverlayShadowsGame();
        gameFileWhenNoOverlay();
        caseInsensitiveLookup();
        sinkRetries();
        savedUnknown();
        emptyCurrentBuild();
        missingLaunchAfterNote();
        doesNotCreateConfig();
        System.out.println("PASS " + checks + " upgrade migration checks");
    }

    private static void codes() {
        eq(UpgradeMigration.codeForId(2), "ru", "id 2");
        eq(UpgradeMigration.codeForId(1), "en", "id 1");
        eq(UpgradeMigration.codeForId(8), "es", "id 8");
        check(UpgradeMigration.codeForId(0) == null, "id 0");
        check(UpgradeMigration.codeForId(9) == null, "id 9");
        eq(UpgradeMigration.codeForConfigLanguage("Russian"), "ru", "Russian");
        eq(UpgradeMigration.codeForConfigLanguage("czech"), "cs", "czech");
        check(UpgradeMigration.codeForConfigLanguage("klingon") == null, "klingon");
        check(UpgradeMigration.codeForConfigLanguage(null) == null, "null language");
        check(UpgradeMigration.isV01("1:1796066072776"), "v01 stamp");
        check(!UpgradeMigration.isV01("2:1796066072776"), "v02 stamp");
        check(!UpgradeMigration.isV01("1:"), "empty stamp");
        check(!UpgradeMigration.isV01("01:123"), "padded version");
    }

    private static void parser() {
        byte[] same = latin("Cfg.Gamma = 1.00\r\nCfg.Brightness = 0.50\r\nCfg.Contrast = 0.50\r\nCfg.Gamma = 1e0\r\n");
        UpgradeMigration.Rewrite kept = UpgradeMigration.rewriteBytes(same);
        eq(kept.status, "ok", "identity status");
        check(!kept.changed, "identity changed");
        sameBytes(kept.bytes, same, "identity bytes");

        UpgradeMigration.Rewrite scientific = UpgradeMigration.rewriteBytes(latin("Cfg.Gamma = 2e0\r\nCfg.Brightness = .75\r\n"));
        eq(scientific.status, "ok", "scientific status");
        sameBytes(scientific.bytes, latin("Cfg.Gamma = 1\r\nCfg.Brightness = 0.5\r\n"), "scientific bytes");
        eq(scientific.gamma, "2e0", "scientific token");
        eq(scientific.brightness, ".75", "dot token");

        byte[] comment = latin("-- Cfg.Gamma = 2\r\nCfg.GammaFactor = 9\r\nCfg.Gamma = 2 \r\n");
        sameBytes(UpgradeMigration.rewriteBytes(comment).bytes, latin("-- Cfg.Gamma = 2\r\nCfg.GammaFactor = 9\r\nCfg.Gamma = 1 \r\n"), "comment and factor");

        UpgradeMigration.Rewrite last = UpgradeMigration.rewriteBytes(latin("Cfg.Language = \"english\"\nCfg.Language = \"Russian\"\n"));
        eq(last.language, "Russian", "last language");
        check(!last.languageInvalid, "last language valid");

        UpgradeMigration.Rewrite bare = UpgradeMigration.rewriteBytes(latin("Cfg.Language = russian\nCfg.Gamma = 2\n"));
        check(bare.languageInvalid, "bare language");
        eq(bare.status, "ok", "bare language still rewrites color");

        eq(UpgradeMigration.rewriteBytes(latin("Cfg.Gamma = {1}\n")).status, "unsafe", "table gamma");
        eq(UpgradeMigration.rewriteBytes(latin("Cfg.Gamma = 1,\n")).status, "unsafe", "trailing comma");
        byte[] huge = new byte[UpgradeMigration.MAX_CONFIG_BYTES + 1];
        eq(UpgradeMigration.rewriteBytes(huge).status, "unsafe", "parser cap");
    }

    private static void exactOverlay() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            byte[] launch = world.launchBytes();
            byte[] overlay = latin("Cfg.Language = \"russian\"\r\n"
                + "Cfg.Gamma = 2\r\n"
                + "Cfg.Brightness = .75\r\n"
                + "Cfg.Contrast = 0.35\r\n"
                + "Cfg.MouseSensitivity = 0.35\r\n"
                + "-- Cfg.Gamma = 2\r\n"
                + "Cfg.GammaFactor = 9\r\n"
                + "Other = caf\u00e9\r\n");
            byte[] expected = latin("Cfg.Language = \"russian\"\r\n"
                + "Cfg.Gamma = 1\r\n"
                + "Cfg.Brightness = 0.5\r\n"
                + "Cfg.Contrast = 0.5\r\n"
                + "Cfg.MouseSensitivity = 0.35\r\n"
                + "-- Cfg.Gamma = 2\r\n"
                + "Cfg.GammaFactor = 9\r\n"
                + "Other = caf\u00e9\r\n");
            byte[] game = latin("Cfg.Language = \"english\"\r\nCfg.Gamma = 2\r\nCfg.Brightness = .75\r\nCfg.Contrast = 0.35\r\n");
            world.write(world.overlay(), overlay);
            world.write(world.gameConfig(), game);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "applied", "exact status");
            eq(outcome.adopted, "ru", "exact language");
            check(outcome.configChanged, "exact changed");
            check(!outcome.memoryReset, "exact memory");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), expected, "overlay");
            sameBytes(Files.readAllBytes(world.gameConfig().toPath()), game, "game file");
            sameBytes(world.launchBytes(), launch, "launch record");
            eq(world.marker().getProperty("legacyGamma"), "2", "saved gamma");
            eq(world.marker().getProperty("legacyBrightness"), ".75", "saved brightness");
            eq(world.marker().getProperty("legacyContrast"), "0.35", "saved contrast");
            eq(world.marker().getProperty("legacyLanguage"), "russian", "saved language");
            eq(world.marker().getProperty("sourceBuild"), "1:1796066072776", "source");
            eq(world.marker().getProperty("targetBuild"), CURRENT, "target installation");
            int sinks = world.sinks;
            eq(sinks, 1, "one adopt");
            UpgradeMigration.Outcome again = world.run(true, true, true, null, false);
            eq(again.status, "done", "second status");
            check(again.adopted == null, "second adopt");
            check(!again.configChanged, "second changed");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), expected, "overlay stable");
            eq(world.sinks, sinks, "sink once");
        } finally { world.delete(); }
    }

    private static void directStartAfterRecord() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 2\nCfg.Brightness = .75\nCfg.Contrast = 0.35\n"));
            UpgradeMigration.Outcome noted = UpgradeMigration.note(world.files, CURRENT);
            eq(noted.status, "noted", "note");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 2\nCfg.Brightness = .75\nCfg.Contrast = 0.35\n"), "note leaves config");
            world.launch("build=2\\:" + "1800000000000\nstarted=1\nrenderer=vulkan\n");
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "applied", "direct status");
            eq(outcome.adopted, "ru", "direct language");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 1\nCfg.Brightness = 0.5\nCfg.Contrast = 0.5\n"), "direct config");
        } finally { world.delete(); }
    }

    private static void launcherPassThenGamePass() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 2\n"));
            UpgradeMigration.Outcome launcher = world.run(false, false, true, null, false);
            eq(launcher.status, "noted", "launcher records version only");
            check(launcher.adopted == null, "launcher does not adopt");
            eq(world.sinks, 0, "launcher sink");
            eq(world.marker().getProperty("language"), "pending", "language waits");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 2\n"), "launcher leaves profile untouched");
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            UpgradeMigration.Outcome game = world.run(true, true, true, null, false);
            eq(game.status, "applied", "game adopts");
            eq(game.adopted, "ru", "game language");
            check(game.configChanged, "game migrates selected profile");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 1\n"), "still identity");
            eq(world.run(true, true, true, null, false).status, "done", "then done");
            eq(world.sinks, 1, "adopt once");
        } finally { world.delete(); }
    }

    private static void missedAfterFrame() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Language = \"russian\"\nCfg.Gamma = 2\n"));
            eq(UpgradeMigration.note(world.files, CURRENT).status, "noted", "miss note");
            world.launch("build=2\\:1800000000000\nreached=1\nstarted=1\n");
            byte[] before = Files.readAllBytes(world.overlay().toPath());
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "missed", "missed status");
            check(outcome.adopted == null, "missed language");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), before, "missed bytes");
            eq(world.sinks, 0, "missed sink");
            eq(world.marker().getProperty("language"), "skip-late", "missed skip");
            eq(world.run(true, true, true, null, false).status, "done", "missed stays");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), before, "missed stays bytes");
        } finally { world.delete(); }
    }

    private static void alreadyAppliedSurvivesLaterEdit() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n"));
            eq(world.run(true, true, true, null, false).adopted, "ru", "edit setup");
            world.write(world.overlay(), latin("Cfg.Gamma = 4\nCfg.Language = \"russian\"\n"));
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            UpgradeMigration.Outcome outcome = world.run(true, true, true, "ru", false);
            eq(outcome.status, "done", "edit done");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 4\nCfg.Language = \"russian\"\n"), "user gamma");
        } finally { world.delete(); }
    }

    private static void secondProfileBeforeFrame() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Brightness = .75\nCfg.Contrast = 0.35\nCfg.Language = \"russian\"\n"));
            eq(world.run(true, true, true, null, false).status, "applied", "profile A");
            File otherRoot = new File(world.root, "qa-userdata");
            File other = new File(otherRoot, "overlay/Bin/config.ini");
            byte[] otherOriginal = latin("Cfg.Gamma = 2\nCfg.Language = \"english\"\n");
            world.write(other, otherOriginal);
            UpgradeMigration.Outcome second = UpgradeMigration.run(world.files, world.game, otherRoot, CURRENT, true, true, true, null, false, world);
            eq(second.status, "done", "profile B");
            check(!second.configChanged, "profile B unchanged");
            sameBytes(Files.readAllBytes(other.toPath()), otherOriginal, "profile B remains intact");
            UpgradeMigration.Outcome empty = UpgradeMigration.run(world.files, world.game,
                new File(world.root, "empty-profile"), CURRENT, true, true, true, "ru", false, world);
            check(!empty.memoryReset, "a different empty profile is not reset in memory");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 1\nCfg.Brightness = 0.5\nCfg.Contrast = 0.5\nCfg.Language = \"russian\"\n"), "profile A stays");
            world.write(world.overlay(), latin("Cfg.Gamma = 4\nCfg.Brightness = 0.5\nCfg.Contrast = 0.5\nCfg.Language = \"russian\"\n"));
            world.run(true, true, true, "ru", false);
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 4\nCfg.Brightness = 0.5\nCfg.Contrast = 0.5\nCfg.Language = \"russian\"\n"), "A edit kept");
        } finally { world.delete(); }
    }

    private static void secondProfileAfterFrame() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n"));
            world.run(true, true, true, null, false);
            world.launch("build=2\\:1800000000000\nreached=1\n");
            File otherRoot = new File(world.root, "late");
            File other = new File(otherRoot, "overlay/Bin/config.ini");
            byte[] original = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
            world.write(other, original);
            UpgradeMigration.Outcome late = UpgradeMigration.run(world.files, world.game, otherRoot, CURRENT, true, true, true, "ru", false, world);
            eq(late.status, "done", "late profile");
            check(!late.configChanged, "late unchanged flag");
            sameBytes(Files.readAllBytes(other.toPath()), original, "late bytes");
        } finally { world.delete(); }
    }

    private static void selectedProfileOnly() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            byte[] original = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
            world.write(world.overlay(), original);
            File custom = new File(world.root, "custom-userdata");
            File customConfig = new File(custom, "overlay/Bin/config.ini");
            world.write(customConfig, original);
            eq(world.run(false, false, true, null, false).status, "noted", "launcher only notes");
            eq(world.run(true, false, true, null, false).status, "noted", "non-authoritative caller cannot rewrite");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "note leaves default profile intact");
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            UpgradeMigration.Outcome result = UpgradeMigration.run(world.files, world.game, custom,
                CURRENT, true, true, true, null, false, world);
            check(result.configChanged, "selected profile migrated");
            sameBytes(Files.readAllBytes(customConfig.toPath()),
                latin("Cfg.Gamma = 1\nCfg.Language = \"russian\"\n"), "selected profile identity");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "default profile untouched");
        } finally { world.delete(); }
    }

    private static void secondProfileAfterReinstall() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n"));
            eq(world.run(true, true, true, null, false).status, "applied", "first install migrated");
            world.launch("build=2\\:1800000000000\nreached=1\n");
            File second = new File(world.root, "second-userdata");
            File config = new File(second, "overlay/Bin/config.ini");
            byte[] userSettings = latin("Cfg.Gamma = 2\nCfg.Brightness = .75\nCfg.Contrast = 0.35\n");
            world.write(config, userSettings);
            UpgradeMigration.Outcome result = UpgradeMigration.run(world.files, world.game, second,
                "2:1800000000001", true, true, true, "ru", false, world);
            check(!result.configChanged, "reinstall preserves another profile");
            sameBytes(Files.readAllBytes(config.toPath()), userSettings, "reinstall preserves color values");
        } finally { world.delete(); }
    }

    private static void failedMigrationAfterFrame() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = {1}\n"));
            eq(world.run(true, true, true, null, false).status, "pending-unsafe", "unsafe setup");
            world.launch("build=2\\:1800000000000\nreached=1\n");
            eq(UpgradeMigration.note(world.files, CURRENT).status, "missed", "note closes old attempt");
            world.write(world.overlay(), latin("Cfg.Gamma = 4\n"));
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            check(!world.run(true, true, true, null, false).configChanged, "retry keeps later choice");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 4\n"), "retry bytes");
        } finally { world.delete(); }
    }

    private static void version2() throws Exception {
        World world = new World();
        try {
            world.launch("build=2\\:1795684010836\nreached=1\n");
            byte[] original = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
            world.write(world.overlay(), original);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "not-upgrade", "version 2");
            check(!new File(world.files, UpgradeMigration.MARKER_NAME).exists(), "version 2 marker");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "version 2 bytes");
            eq(world.sinks, 0, "version 2 sink");
            world.launch("build=10\\:123\n");
            eq(world.run(true, true, true, null, false).status, "not-upgrade", "version 10");
        } finally { world.delete(); }
    }

    private static void freshInstall() throws Exception {
        World world = new World();
        try {
            byte[] original = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
            world.write(world.overlay(), original);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "not-upgrade", "fresh");
            check(!new File(world.files, UpgradeMigration.MARKER_NAME).exists(), "fresh marker");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "fresh bytes");
            eq(world.sinks, 0, "fresh sink");
        } finally { world.delete(); }
    }

    private static void malformed() throws Exception {
        String[] stamps = {"build=1\n", "build=1:\n", "build=1:abc\n", "build=01:123\n", "build=1:0123\n", "build=1:1:2\n", "build=1:0\n", "build=\n"};
        for (String stamp : stamps) {
            World world = new World();
            try {
                world.launch(stamp);
                byte[] original = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
                world.write(world.overlay(), original);
                UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
                eq(outcome.status, "malformed", stamp.trim());
                check(!new File(world.files, UpgradeMigration.MARKER_NAME).exists(), stamp.trim() + " marker");
                sameBytes(Files.readAllBytes(world.overlay().toPath()), original, stamp.trim() + " bytes");
                eq(world.sinks, 0, stamp.trim() + " sink");
            } finally { world.delete(); }
        }
    }

    private static void unreadableLaunch() throws Exception {
        World world = new World();
        try {
            world.launch("bad=\\uZZZZ\n");
            byte[] original = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
            world.write(world.overlay(), original);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "launch-unreadable", "unreadable");
            check(!new File(world.files, UpgradeMigration.MARKER_NAME).exists(), "unreadable marker");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "unreadable bytes");
        } finally { world.delete(); }
    }

    private static void explicitChoices() throws Exception {
        for (String choice : new String[] {"system", "en", "ru"}) {
            World world = new World();
            try {
                world.launch(V01);
                world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n"));
                UpgradeMigration.Outcome outcome = world.run(true, true, true, choice, false);
                eq(outcome.status, "applied", choice + " status");
                check(outcome.adopted == null, choice + " adopt");
                eq(world.sinks, 0, choice + " sink");
                eq(world.marker().getProperty("language"), "skip-explicit", choice + " marker");
                sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 1\nCfg.Language = \"russian\"\n"), choice + " gamma");
            } finally { world.delete(); }
        }
    }

    private static void legacyHolds() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n"));
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, true);
            eq(outcome.status, "applied", "legacy status");
            check(outcome.adopted == null, "legacy adopt");
            eq(world.marker().getProperty("language"), "skip-legacy", "legacy marker");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 1\nCfg.Language = \"russian\"\n"), "legacy gamma");
        } finally { world.delete(); }
    }

    private static void unknownLanguage() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Language = \"klingon\"\nCfg.Gamma = 2\n"));
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "applied", "unknown status");
            check(outcome.adopted == null, "unknown adopt");
            eq(world.marker().getProperty("language"), "skip-invalid", "unknown marker");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"klingon\"\nCfg.Gamma = 1\n"), "unknown gamma");
        } finally { world.delete(); }
    }

    private static void absentLanguage() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Resolution = \"800x600\"\n"));
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.adopted, null, "absent adopt");
            eq(world.marker().getProperty("language"), "skip-absent", "absent marker");
            eq(world.marker().getProperty("legacyLanguage"), "absent", "absent token");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 1\nCfg.Resolution = \"800x600\"\n"), "absent gamma");
        } finally { world.delete(); }
    }

    private static void identityBytes() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            byte[] original = latin("Cfg.Gamma = 1.00\r\nCfg.Brightness = 0.50\r\nCfg.Contrast = 0.50\r\nCfg.Gamma = 1e0\r\nCfg.Language = \"german\"\r\n");
            world.write(world.overlay(), original);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "applied", "identity status");
            check(!outcome.configChanged, "identity flag");
            eq(outcome.adopted, "de", "identity language");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "identity file");
            eq(world.run(true, true, true, null, false).status, "done", "identity done");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "identity still");
        } finally { world.delete(); }
    }

    private static void partialGamma() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\n"));
            world.run(true, true, true, null, false);
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 1\n"), "partial");
            eq(world.marker().getProperty("legacyGamma"), "2", "partial gamma");
            eq(world.marker().getProperty("legacyBrightness"), "absent", "partial brightness");
            eq(world.marker().getProperty("legacyContrast"), "absent", "partial contrast");
            eq(world.marker().getProperty("language"), "skip-absent", "partial language");
        } finally { world.delete(); }
    }

    private static void scientificAndDot() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2e0\nCfg.Brightness = .75\nCfg.Contrast = 0.50\n"));
            world.run(true, true, true, null, false);
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 1\nCfg.Brightness = 0.5\nCfg.Contrast = 0.50\n"), "scientific file");
            eq(world.marker().getProperty("legacyContrast"), "0.50", "kept contrast token");
        } finally { world.delete(); }
    }

    private static void unsafeAssignment() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            byte[] original = latin("Cfg.Gamma = {1}\nCfg.Language = \"russian\"\nCfg.Brightness = .75\n");
            world.write(world.overlay(), original);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "pending-unsafe", "unsafe");
            check(!outcome.configChanged, "unsafe changed");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "unsafe bytes");
            eq(world.marker().getProperty("gamma"), "pending", "unsafe not done");
            eq(world.sinks, 0, "unsafe sink");
            eq(world.run(true, true, true, null, false).status, "pending-unsafe", "unsafe retry");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "unsafe retry bytes");
        } finally { world.delete(); }
    }

    private static void oversize() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            byte[] original = new byte[UpgradeMigration.MAX_CONFIG_BYTES + 1];
            Arrays.fill(original, (byte) 'x');
            world.write(world.overlay(), original);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "pending-unsafe", "oversize");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "oversize bytes");
            eq(world.marker().getProperty("gamma"), "pending", "oversize pending");
        } finally { world.delete(); }
    }

    private static void memoryThenFile() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            UpgradeMigration.Outcome memory = world.run(true, true, true, null, false);
            eq(memory.status, "memory", "memory");
            check(memory.memoryReset, "memory flag");
            check(memory.adopted == null, "memory language");
            check(!world.overlay().exists(), "no invented config");
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            byte[] appeared = latin("Cfg.Gamma = 3\nCfg.Language = \"russian\"\n");
            world.write(world.overlay(), appeared);
            UpgradeMigration.Outcome kept = world.run(true, true, true, null, false);
            eq(kept.status, "kept", "kept");
            check(kept.adopted == null, "kept language");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), appeared, "kept bytes");
            eq(world.marker().getProperty("language"), "skip-late", "kept skip");
            eq(world.sinks, 0, "kept sink");
            eq(world.run(true, true, true, null, false).status, "done", "kept done");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), appeared, "kept stays");
        } finally { world.delete(); }
    }

    private static void memoryFlagRepeats() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            check(world.run(true, true, true, null, false).memoryReset, "first flag");
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            UpgradeMigration.Outcome again = world.run(true, true, true, null, false);
            eq(again.status, "memory", "second memory");
            check(again.memoryReset, "second flag");
            check(!world.overlay().exists(), "still no config");
            UpgradeMigration.Outcome other = UpgradeMigration.run(world.files, world.game,
                new File(world.root, "other-empty-profile"), CURRENT, true, true, true, null, false, world);
            check(!other.memoryReset, "memory reset is confined to the selected profile");
        } finally { world.delete(); }
    }

    private static void emptyOverlayShadowsGame() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), new byte[0]);
            byte[] game = latin("Cfg.Gamma = 2\nCfg.Language = \"russian\"\n");
            world.write(world.gameConfig(), game);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "applied", "empty overlay");
            eq(world.marker().getProperty("language"), "skip-absent", "empty language");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), new byte[0], "empty stays");
            sameBytes(Files.readAllBytes(world.gameConfig().toPath()), game, "shadowed game");
            eq(world.sinks, 0, "empty sink");
        } finally { world.delete(); }
    }

    private static void gameFileWhenNoOverlay() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            byte[] game = latin("Cfg.Language = \"polish\"\nCfg.Gamma = 2\n");
            world.write(world.gameConfig(), game);
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.adopted, "pl", "install language");
            sameBytes(Files.readAllBytes(world.gameConfig().toPath()), latin("Cfg.Language = \"polish\"\nCfg.Gamma = 1\n"), "install gamma");
            check(!world.overlay().exists(), "no overlay created");
        } finally { world.delete(); }
    }

    private static void caseInsensitiveLookup() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            File odd = new File(world.user, "overlay/BIN/CONFIG.INI");
            world.write(odd, latin("Cfg.Language = \"spanish\"\nCfg.Gamma = 2\n"));
            File found = UpgradeMigration.effectiveConfig(world.game, world.user);
            check(found != null && found.isFile(), "found odd case");
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.adopted, "es", "odd language");
            sameBytes(Files.readAllBytes(found.toPath()), latin("Cfg.Language = \"spanish\"\nCfg.Gamma = 1\n"), "odd gamma");
        } finally { world.delete(); }
    }

    private static void sinkRetries() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Language = \"french\"\nCfg.Gamma = 2\n"));
            world.sinkOk = false;
            UpgradeMigration.Outcome first = world.run(true, true, true, null, false);
            eq(first.status, "applied", "sink fail status");
            check(first.adopted == null, "sink fail adopt");
            eq(world.marker().getProperty("language"), "pending", "sink pending");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"french\"\nCfg.Gamma = 1\n"), "sink gamma");
            world.sinkOk = true;
            world.launch("build=2\\:1800000000000\nreached=1\n");
            UpgradeMigration.Outcome second = world.run(true, true, true, null, false);
            eq(second.adopted, "fr", "sink retry");
            eq(world.marker().getProperty("language"), "adopted", "sink adopted");
            int sinks = world.sinks;
            eq(world.run(true, true, true, null, false).status, "done", "sink done");
            eq(world.sinks, sinks, "sink stopped");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"french\"\nCfg.Gamma = 1\n"), "sink stable");
        } finally { world.delete(); }
    }

    private static void savedUnknown() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Language = \"italian\"\nCfg.Gamma = 2\n"));
            UpgradeMigration.Outcome outcome = world.run(true, true, false, null, false);
            eq(outcome.adopted, null, "unknown choice");
            eq(world.marker().getProperty("language"), "skip-explicit", "unknown choice marker");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Language = \"italian\"\nCfg.Gamma = 1\n"), "unknown choice gamma");
        } finally { world.delete(); }
    }

    private static void emptyCurrentBuild() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\nCfg.Language = \"czech\"\n"));
            UpgradeMigration.Outcome open = world.runAs("", true, true, true, null, false);
            eq(open.status, "applied", "empty build while v01");
            eq(open.adopted, "cs", "empty build language");
            world.write(world.overlay(), latin("Cfg.Gamma = 4\nCfg.Language = \"czech\"\n"));
            world.launch("build=2\\:1800000000000\nstarted=1\n");
            UpgradeMigration.Outcome closed = world.runAs("", true, true, true, null, false);
            eq(closed.status, "done", "empty build after record");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), latin("Cfg.Gamma = 4\nCfg.Language = \"czech\"\n"), "empty build leaves edit");
        } finally { world.delete(); }
    }

    private static void missingLaunchAfterNote() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.write(world.overlay(), latin("Cfg.Gamma = 2\n"));
            UpgradeMigration.note(world.files, CURRENT);
            check(new File(world.files, "launcher/launch-painkiller.properties").delete(), "delete launch");
            byte[] original = Files.readAllBytes(world.overlay().toPath());
            UpgradeMigration.Outcome outcome = world.run(true, true, true, null, false);
            eq(outcome.status, "pending-window", "missing launch");
            sameBytes(Files.readAllBytes(world.overlay().toPath()), original, "missing launch bytes");
            eq(world.marker().getProperty("gamma"), "pending", "missing launch pending");
        } finally { world.delete(); }
    }

    private static void doesNotCreateConfig() throws Exception {
        World world = new World();
        try {
            world.launch(V01);
            world.run(true, false, true, null, false);
            check(!world.overlay().exists(), "launcher creates nothing");
            check(!world.gameConfig().exists(), "launcher creates no game config");
            eq(world.run(true, false, true, null, false).status, "noted", "still waiting for the selected profile");
        } finally { world.delete(); }
    }

    private static byte[] latin(String text) { return text.getBytes(StandardCharsets.ISO_8859_1); }

    private static void eq(Object got, Object expect, String name) {
        checks++;
        if (expect == null ? got != null : !expect.equals(got))
            throw new AssertionError(name + " got=[" + got + "] expect=[" + expect + "]");
    }

    private static void check(boolean condition, String name) {
        checks++;
        if (!condition) throw new AssertionError(name);
    }

    private static void sameBytes(byte[] got, byte[] expect, String name) {
        checks++;
        if (!Arrays.equals(got, expect))
            throw new AssertionError(name + "\n got " + preview(got) + "\n expect " + preview(expect));
    }

    private static String preview(byte[] data) {
        StringBuilder out = new StringBuilder();
        int n = Math.min(data.length, 180);
        for (int i = 0; i < n; i++) {
            int value = data[i] & 0xff;
            out.append(value >= 32 && value < 127 ? (char) value : '.');
        }
        if (data.length > n) out.append("…");
        return out.toString();
    }

    private static void deleteTree(File file) {
        File[] kids = file.listFiles();
        if (kids != null) for (File kid : kids) deleteTree(kid);
        file.delete();
    }

    private static final class World implements UpgradeMigration.LanguageSink {
        final File root;
        final File files;
        final File game;
        final File user;
        int sinks;
        boolean sinkOk = true;

        World() throws IOException {
            root = Files.createTempDirectory("pk-upgrade-").toFile();
            files = new File(root, "files");
            game = new File(root, "game");
            user = new File(root, "userdata");
            if (!files.mkdirs() || !game.mkdirs() || !user.mkdirs()) throw new IOException("temp");
        }

        void launch(String text) throws IOException {
            File dir = new File(files, "launcher");
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("launcher");
            Files.write(new File(dir, UpgradeMigration.LAUNCH_NAME).toPath(), text.getBytes(StandardCharsets.ISO_8859_1));
        }

        byte[] launchBytes() throws IOException {
            return Files.readAllBytes(new File(new File(files, "launcher"), UpgradeMigration.LAUNCH_NAME).toPath());
        }

        File overlay() { return new File(user, "overlay/Bin/config.ini"); }
        File gameConfig() { return new File(game, "Bin/config.ini"); }

        void write(File file, byte[] bytes) throws IOException {
            File parent = file.getParentFile();
            if (parent != null && !parent.isDirectory() && !parent.mkdirs() && !parent.isDirectory()) throw new IOException(parent.getPath());
            Files.write(file.toPath(), bytes);
        }

        UpgradeMigration.Outcome run(boolean read, boolean authoritative, boolean known, String saved, boolean legacy) {
            return runAs(CURRENT, read, authoritative, known, saved, legacy);
        }

        UpgradeMigration.Outcome runAs(String build, boolean read, boolean authoritative, boolean known, String saved, boolean legacy) {
            return UpgradeMigration.run(files, game, user, build, read, authoritative, known, saved, legacy, this);
        }

        Properties marker() throws IOException {
            Properties values = new Properties();
            try (FileInputStream in = new FileInputStream(new File(files, UpgradeMigration.MARKER_NAME))) {
                values.load(in);
            }
            return values;
        }

        @Override public boolean adopt(String code) {
            sinks++;
            return sinkOk;
        }

        void delete() { deleteTree(root); }
    }
}
