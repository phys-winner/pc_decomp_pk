"""Execute the actual shared/custom launcher RAM and saved-choice resolvers in Java."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from test_large_address_runtime import body


HARNESS = r'''
public class MemoryOptionsProbe {
    static long ram;
    static boolean is64 = true, managerPresent = true;
    static String saved;
    static final String PREFS = "fixture";
    static class FakeProcess { static boolean is64Bit() { return is64; } }
    static class Context {
        static final String ACTIVITY_SERVICE = "activity";
        static final int MODE_PRIVATE = 0;
        Object getSystemService(String name) { return managerPresent ? new ActivityManager() : null; }
        Preferences getSharedPreferences(String name, int mode) { return new Preferences(); }
    }
    static class Preferences { boolean getBoolean(String key, boolean fallback) { return saved == null ? fallback : "1".equals(saved); } }
    static class ActivityManager {
        static class MemoryInfo { long totalMem; }
        void getMemoryInfo(MemoryInfo memory) { memory.totalMem = ram; }
    }
    static class Spec { static class Option { String key, value; int defaultMinRamGiB; boolean arm64Only; } }
    static class State {
        static final String CHOICES = "choices";
        static String get(Context context, String file, String key, String fallback) { return saved == null ? fallback : saved; }
    }
    /* PRODUCTION_RESOLVER */
    static boolean enabled(Context context) { /* RESOLVE_CALL */ }
    static void check(boolean value, String reason) { if (!value) throw new AssertionError(reason); }
    public static void main(String[] args) {
        Context context = new Context();
        ram = (5L << 30) - 1; check(!enabled(context), "below 5 GiB");
        ram++; check(enabled(context), "exactly 5 GiB");
        ram = 12L << 30; check(enabled(context), "64-bit RAM count");
        ram = 0; check(!enabled(context), "missing RAM information");
        saved = "1"; check(enabled(context), "explicit enable overrides RAM default");
        is64 = false; check(!enabled(context), "32-bit process cannot enable 4 GiB even with saved enable");
        is64 = true; saved = "0"; ram = 12L << 30; check(!enabled(context), "explicit disable overrides RAM default");
        saved = null; managerPresent = false; check(!enabled(context), "missing ActivityManager defaults off");
        saved = "1"; check(enabled(context), "saved enable survives missing ActivityManager");
        System.out.println("PASS actual option resolver: RAM boundary, 64-bit arithmetic, saved on/off, ARM32 exclusion, missing service");
    }
}
'''


def java_tool(name):
    home = os.environ.get("JAVA_HOME")
    candidate = Path(home) / "bin" / (name + ".exe") if home else None
    return str(candidate) if candidate and candidate.is_file() else shutil.which(name) or name


def check_project(project):
    if project.name in ("the_void", "stronghold_crusader"):
        relative = "android/app/src/org/thevoid/port/Launcher.java" if project.name == "the_void" else "android/app/src/org/stronghold/port/LauncherActivity.java"
        text = (project / relative).read_text(encoding="utf-8")
        resolver = body(text, "    static boolean largeAddressAware(")
        call = "return largeAddressAware(context);"
    else:
        root = project if project.name == "launcher" else project / "android/launcher"
        if not (root / "android/src/port/launcher/Launch.java").is_file():
            root = project.parent / "launcher"
        text = (root / "android/src/port/launcher/Launch.java").read_text(encoding="utf-8")
        resolver = body(text, "    static String option(Context") + body(text, "    static String memoryDefault(")
        call = ('Spec.Option option = new Spec.Option(); option.key = "large_address_aware"; option.value = "0"; '
                'option.defaultMinRamGiB = 5; option.arm64Only = true; return "1".equals(option(context, option));')
    resolver = resolver.replace("android.os.Process", "FakeProcess").replace("android.app.ActivityManager", "ActivityManager")
    source = HARNESS.replace("/* PRODUCTION_RESOLVER */", resolver).replace("/* RESOLVE_CALL */", call)
    out = project / "build/tests/large-address-options"
    out.mkdir(parents=True, exist_ok=True)
    (out / "MemoryOptionsProbe.java").write_text(source, encoding="utf-8")
    subprocess.run([java_tool("javac"), "--release", "8", "-encoding", "UTF-8", "MemoryOptionsProbe.java"], cwd=out, check=True, capture_output=True)
    result = subprocess.run([java_tool("java"), "MemoryOptionsProbe"], cwd=out, check=True, capture_output=True, text=True)
    print(project.name + ": " + result.stdout.strip())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    check_project(parser.parse_args().project.resolve())
