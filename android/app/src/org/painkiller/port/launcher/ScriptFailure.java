package org.painkiller.port.launcher;

import android.content.Context;

/** Script initialization can present a splash before refusing to start. */
public final class ScriptFailure {
    private ScriptFailure() { }

    public static void beforeFirstFrame(Context context, String distribution) {
        State.put(context, State.launch(distribution), "reached", "0");
    }
}
