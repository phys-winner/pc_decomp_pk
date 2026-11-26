"""Run the real Turnip download job with local HTTP fixtures and isolated launcher state."""
import os
from pathlib import Path
import subprocess
import tempfile


def check(root, folder):
    from run_tests import android_jar, java_tool

    work = folder / "driver-download"
    work.mkdir()
    stubs = {
        "android/content/Context.java": """package android.content;
public class Context {
    public Context getApplicationContext(){return this;}
    public java.io.File getFilesDir(){throw new UnsupportedOperationException();}
    public java.io.File getCacheDir(){throw new UnsupportedOperationException();}
    public String getPackageName(){return "org.example.port";}
    public ContentResolver getContentResolver(){throw new UnsupportedOperationException();}
}""",
        "android/content/ContextWrapper.java": """package android.content;
public class ContextWrapper extends Context { public ContextWrapper(Context base){} }""",
        "android/os/CancellationSignal.java": """package android.os;
public final class CancellationSignal {
    public interface OnCancelListener {void onCancel();}
    private boolean cancelled;private OnCancelListener listener;
    public synchronized boolean isCanceled(){return cancelled;}
    public void cancel(){OnCancelListener notify;
        synchronized(this){if(cancelled)return;cancelled=true;notify=listener;}
        if(notify!=null)notify.onCancel();
    }
    public void setOnCancelListener(OnCancelListener value){boolean notify;
        synchronized(this){listener=value;notify=cancelled;}
        if(notify&&value!=null)value.onCancel();
    }
}""",
    }
    sources = [root / "tests/TurnipDownloadSelfcheck.java"]
    for name, content in stubs.items():
        path = work / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        sources.append(path)
    jar = android_jar()
    production = folder / "classes"
    subprocess.run([java_tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8",
                    "-cp", os.pathsep.join(map(str, [production, jar])), "-d", str(work), *map(str, sources)], check=True)
    subprocess.run([java_tool("java"), "-ea", "-cp", os.pathsep.join(map(str, [work, production, jar])),
                    "port.launcher.TurnipDownloadSelfcheck", str(work / "data")], check=True, timeout=60)
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-turnip-") as temporary:
        folder = Path(temporary)
        root = Path(__file__).resolve().parents[1]
        classes = folder / "classes"
        classes.mkdir()
        from run_tests import android_jar, java_tool

        subprocess.run([java_tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8",
                        "-cp", str(android_jar()), "-d", str(classes),
                        *map(str, (root / "android/src/port/launcher").glob("*.java"))], check=True)
        check(root, folder)
