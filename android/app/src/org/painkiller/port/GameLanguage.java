package org.painkiller.port;

import android.content.Context;
import android.content.SharedPreferences;
import java.io.File;
import java.util.Collections;
import org.painkiller.port.launcher.Launch;
import org.painkiller.port.launcher.PortHooks;

/** The launcher's game-language choice and the migration from Options → Android. */
public final class GameLanguage implements PortHooks {
    @Override public void addLauncherActions(android.app.Activity activity, android.widget.LinearLayout parent) {
        org.painkiller.port.launcher.Mods.addAction(activity, parent);
    }
    @Override public boolean optionResult(android.app.Activity activity, int request, int result, android.content.Intent data) {
        return org.painkiller.port.launcher.Mods.result(activity, request, result, data);
    }
    @Override public void prepare(Context context, String distribution, android.content.Intent intent) {
        org.painkiller.port.launcher.Mods.prepare(context, intent);
    }
    @Override public String[] startOffer(Context context) { return org.painkiller.port.launcher.Mods.startOffer(context); }
    @Override public boolean startOfferAnswer(Context context, boolean accept) { return org.painkiller.port.launcher.Mods.startAnswer(context, accept); }
    @Override public String logFile(Context context, String distribution) { return org.painkiller.port.launcher.Mods.logFile(context); }
    static final String OPTION = "game_language";
    private static final String LEGACY_KEY = "gameLanguage";

    /** 1-based ids also used by Port.lua to report the language actually loaded. */
    static String codeForId(int id) { return UpgradeMigration.codeForId(id); }

    static String resolve(String choice, String deviceLanguage) {
        String code = choice;
        if (code == null || "system".equals(code)) {
            code = deviceLanguage;
            if ("uk".equals(code) || "be".equals(code)) code = "ru";
            if ("sk".equals(code)) code = "cs";
        }
        for (String supported : UpgradeMigration.LANGUAGE_CODES) {
            if (supported.equals(code)) return supported;
        }
        return "en";
    }

    /** Snapshot a versionCode 1 launch record before Launch.attach lets recordStart replace it. */
    static void noteUpgrade(Context context) {
        try {
            UpgradeMigration.note(context.getFilesDir(), installedBuild(context));
        } catch (RuntimeException e) {
            android.util.Log.w("painkiller", "upgrade note", e);
        }
    }

    /**
     * Apply a proven 0.1 upgrade to the folders this start will actually use.
     * A failure is logged and does not stop the game.
     */
    static UpgradeMigration.Outcome prepareForStart(Context context, File gameDir, File userdataDir) {
        try {
            Choice choice = choice(context);
            UpgradeMigration.Outcome outcome = UpgradeMigration.run(context.getFilesDir(), gameDir, userdataDir,
                installedBuild(context), true, true, choice.known, choice.saved, choice.legacyHolds,
                code -> adopt(context, code));
            logOutcome(outcome);
            return outcome;
        } catch (RuntimeException e) {
            android.util.Log.w("painkiller", "upgrade", e);
            return null;
        }
    }

    @Override public void migrate(Context context) {
        // The launcher does not know which userdata extra the game will start with.
        // Snapshot the old version only; prepareForStart handles the actual profile.
        try {
            Choice choice = choice(context);
            UpgradeMigration.Outcome outcome = UpgradeMigration.run(context.getFilesDir(), null,
                null, installedBuild(context), false, false,
                choice.known, choice.saved, choice.legacyHolds, code -> adopt(context, code));
            logOutcome(outcome);
        } catch (RuntimeException e) {
            android.util.Log.w("painkiller", "upgrade", e);
        }
    }

    private static final class Choice {
        final boolean known;
        final String saved;
        final boolean legacyHolds;
        Choice(boolean known, String saved, boolean legacyHolds) {
            this.known = known;
            this.saved = saved;
            this.legacyHolds = legacyHolds;
        }
    }

    private static Choice choice(Context context) {
        boolean legacyHolds = false;
        try {
            legacyHolds = retainLegacy(context);
        } catch (RuntimeException e) {
            legacyHolds = true;
            android.util.Log.w("painkiller", "upgrade legacy language", e);
        }
        try {
            return new Choice(true, Launch.savedOption(context, OPTION), legacyHolds);
        } catch (RuntimeException e) {
            android.util.Log.w("painkiller", "upgrade language choice", e);
            return new Choice(false, null, legacyHolds);
        }
    }

    /** @return true when a valid legacy id is still present and must win over the config file */
    private static boolean retainLegacy(Context context) {
        SharedPreferences legacy = context.getSharedPreferences("port", Context.MODE_PRIVATE);
        Object old = legacy.getAll().get(LEGACY_KEY);
        if (old == null) return false;
        String code = old instanceof Integer ? codeForId((Integer) old) : null;
        if (code != null && Launch.savedOption(context, OPTION) == null && !adopt(context, code)) return true;
        legacy.edit().remove(LEGACY_KEY).commit();
        return false;
    }

    private static boolean adopt(Context context, String code) {
        Launch.adopt(context, Collections.singletonMap("option." + OPTION, code));
        return code.equals(Launch.savedOption(context, OPTION));
    }

    /** Same value as Launch.build. That method is package-private to the launcher. */
    static String installedBuild(Context context) {
        try {
            android.content.pm.PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            long code = android.os.Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode;
            return code + ":" + info.lastUpdateTime;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            return "";
        }
    }

    private static void logOutcome(UpgradeMigration.Outcome outcome) {
        if (outcome == null || "done".equals(outcome.status) || "not-upgrade".equals(outcome.status)) return;
        android.util.Log.i("painkiller", "upgrade " + outcome.status
            + (outcome.adopted != null ? " language=" + outcome.adopted : "")
            + (outcome.configChanged ? " config" : "")
            + (outcome.memoryReset ? " memory" : ""));
    }
}
