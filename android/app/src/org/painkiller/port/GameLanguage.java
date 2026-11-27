package org.painkiller.port;

import android.content.Context;
import android.content.SharedPreferences;
import java.util.Collections;
import org.painkiller.port.launcher.Launch;
import org.painkiller.port.launcher.PortHooks;

/** The launcher's game-language choice and the migration from Options → Android. */
public final class GameLanguage implements PortHooks {
    static final String OPTION = "game_language";
    private static final String LEGACY_KEY = "gameLanguage";
    // These 1-based IDs are also used by Port.lua to report the language actually loaded.
    private static final String[] CODES = {"en", "ru", "cs", "fr", "de", "it", "pl", "es"};

    static String codeForId(int id) {
        return id > 0 && id <= CODES.length ? CODES[id - 1] : null;
    }

    static String resolve(String choice, String deviceLanguage) {
        String code = choice;
        if (code == null || "system".equals(code)) {
            code = deviceLanguage;
            if ("uk".equals(code) || "be".equals(code)) code = "ru";
            if ("sk".equals(code)) code = "cs";
        }
        for (String supported : CODES) {
            if (supported.equals(code)) return supported;
        }
        return "en";
    }

    @Override public void migrate(Context context) {
        SharedPreferences legacy = context.getSharedPreferences("port", Context.MODE_PRIVATE);
        Object old = legacy.getAll().get(LEGACY_KEY);
        if (old == null) return;
        String code = old instanceof Integer ? codeForId((Integer) old) : null;
        if (code != null && Launch.savedOption(context, OPTION) == null) {
            Launch.adopt(context, Collections.singletonMap("option." + OPTION, code));
            // Keep the legacy value available for a retry if writing launcher state failed.
            if (Launch.savedOption(context, OPTION) == null) return;
        }
        legacy.edit().remove(LEGACY_KEY).commit();
    }
}
