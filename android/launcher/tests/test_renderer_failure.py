"""The renderer failure policy (owner's decision, 24 November 2026): when the selected renderer fails the start
stops, nothing switches renderers by itself, and the launcher offers the next available renderer of its list.

1. native/replacements/renderer_failure.h on the PC (tests/renderer_failure_test.c): the record it writes.
2. The header for Android: aarch64 and armv7 in C11 and C++17 without warnings, and the only functions it
   calls are open/write/close, getpid, clock_gettime, getenv (fallback before init) and errno: no allocation.
3. RendererFailure and Renderers.next with the base's real classes (plain Java): the record round trip
   between the native and the Java writers, the window rule, the last start's record, the next renderer.
4. LauncherActivity's offer with small stand-ins: the dialog, the saved choice, one start, Cancel and back
   change nothing, no dialog for an ordinary crash, it waits for focus, work and the driver check.
5. tools/launcher.py: renderers.failureWindowSeconds."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def method(source, declaration):
    match = re.search(r"^    " + re.escape(declaration) + r"[^\n]*\{.*?^    }", source, re.M | re.S)
    assert match, declaration
    return match.group()


def tool(name):
    home = os.environ.get("JAVA_HOME")
    for candidate in ([Path(home) / "bin" / (name + ".exe"), Path(home) / "bin" / name] if home else []):
        if candidate.is_file():
            return str(candidate)
    found = shutil.which(name)
    if not found:
        raise SystemExit(f"{name} not found: set JAVA_HOME")
    return found


def sdk():
    for name in ("ANDROID_HOME", "ANDROID_SDK_ROOT", "ANDROID_SDK"):
        if os.environ.get(name) and Path(os.environ[name]).is_dir():
            return Path(os.environ[name])
    return Path.home() / "AppData/Local/Android/Sdk"


def android_jar():
    platforms = [p for p in (sdk() / "platforms").glob("android-*") if (p / "android.jar").is_file()]
    return max(platforms, key=lambda p: [int(x) for x in re.findall(r"\d+", p.name)]) / "android.jar"


def c_compiler():
    zig = shutil.which("zig")
    if zig:
        return [zig, "cc"]
    for name in ("cc", "gcc", "clang"):
        if shutil.which(name):
            return [shutil.which(name)]
    return None


def native_records(root, folder):
    """Runs the header on the PC; True when the records for the Java side were written."""
    compiler = c_compiler()
    if not compiler:
        print("skipped: no C compiler for renderer_failure_test.c")
        return False
    exe = folder / ("renderer_failure_test.exe" if os.name == "nt" else "renderer_failure_test")
    subprocess.run([*compiler, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-o", str(exe),
                    str(root / "tests/renderer_failure_test.c")], check=True)
    subprocess.run([str(exe), str(folder)], check=True)
    return True


USE = r'''#include "renderer_failure.h"
int port_check_failure(const char *reason, int lost)
{
    port_renderer_failure_init();
    port_renderer_presented();
    return port_renderer_failed(reason, lost);
}
'''
SIGNAL = r'''#include "renderer_failure.h"
#include <signal.h>
static void on_fatal(int sig, siginfo_t *info, void *context)
{
    (void)info; (void)context;
    port_renderer_failed(sig == SIGSEGV ? "SIGSEGV in the driver during vkCreateDevice" : "fatal signal in the driver", 0);
    _exit(1);
}
void port_check_handler(void)
{
    static struct sigaction action;
    action.sa_sigaction = on_fatal;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, 0);
}
'''
# What the header may call: async-signal-safe system calls, errno, getenv for the fallback before init and the
# compiler's 64-bit division helper on 32-bit ARM. No malloc, free, stdio or locks.
ALLOWED = {"open", "write", "close", "getpid", "clock_gettime", "getenv", "__errno", "__aeabi_ldivmod", "__aeabi_uldivmod"}


def ndk_checks(root, folder):
    ndk = sorted((sdk() / "ndk").glob("*"), key=lambda p: [int(x) for x in re.findall(r"\d+", p.name)])
    bin_dir = ndk[-1] / "toolchains/llvm/prebuilt/windows-x86_64/bin" if ndk else None
    if not bin_dir or not (bin_dir / "clang.exe").is_file():
        print("skipped: no NDK for renderer_failure.h")
        return True
    work = folder / "renderer-failure-ndk"
    work.mkdir()
    (work / "use.c").write_text(USE, encoding="utf-8")
    (work / "use.cpp").write_text(USE, encoding="utf-8")
    (work / "signal.c").write_text(SIGNAL, encoding="utf-8")
    include = root / "native/replacements"
    for target in ("aarch64-linux-android26", "armv7a-linux-androideabi26"):
        for source, compiler, std in (("use.c", "clang.exe", "-std=c11"), ("use.cpp", "clang++.exe", "-std=c++17"),
                                      ("signal.c", "clang.exe", "-std=gnu11")):
            obj = work / f"{source}.{target}.o"
            subprocess.run([str(bin_dir / compiler), f"--target={target}", std, "-O2", "-fPIC", "-Wall", "-Wextra", "-Werror",
                            "-I", str(include), "-c", str(work / source), "-o", str(obj)], check=True)
            if source == "signal.c":
                continue
            undefined = subprocess.run([str(bin_dir / "llvm-nm.exe"), "-u", str(obj)], check=True, capture_output=True,
                                       text=True).stdout.split()
            called = {name for name in undefined if name != "U"}
            assert called <= ALLOWED, f"{target} {source}: renderer_failure.h calls {sorted(called - ALLOWED)}"
            assert {"open", "write", "close"} <= called, called
            symbols = subprocess.run([str(bin_dir / "llvm-nm.exe"), str(obj)], check=True, capture_output=True, text=True).stdout
            assert re.search(r"\sV port_renderer_failure_global$", symbols, re.M), "one weak state for every translation unit"
    print("PASS renderer_failure.h for aarch64 and armv7 (C11, C++17, a signal handler) without warnings; it calls only "
          + ", ".join(sorted(ALLOWED - {"__aeabi_uldivmod"})), flush=True)
    return True


CHECK = r'''package port.launcher;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Properties;

public final class RendererFailureCheck {
    private static int checks, failures;

    private static void check(boolean condition, String what) {
        ++checks;
        if (!condition) { ++failures; System.out.println("FAIL " + what); }
    }

    private static Spec.Mode mode(String id, String... aliases) {
        Spec.Mode m = new Spec.Mode();
        m.id = id;
        m.kind = "gles";
        m.title = id;
        m.aliases.addAll(Arrays.asList(aliases));
        return m;
    }

    private static Renderers.Status row(Spec.Mode mode, boolean available) {
        return new Renderers.Status(mode, available, available, available ? null : "disabled here");
    }

    private static String id(Renderers.Status s) { return s == null ? null : s.mode.id; }

    public static void main(String[] args) throws Exception {
        File folder = new File(args[0]);
        boolean nativeRecords = args.length > 1 && "native".equals(args[1]);
        /* 1. The native writer's records: parsed, and the Java writer produces the same bytes. */
        String[][] natives = {
            {"native-start.txt", "start", "vulkan", "eglCreateContext: EGL_BAD_MATCH (0x3009) on Mali-G615 «r47»",
             "eglCreateContext: EGL_BAD_MATCH (0x3009) on Mali-G615 «r47»"},
            {"native-lost.txt", "lost", "native_turnip", "vkQueueSubmit: VK_ERROR_DEVICE_LOST (-4) frame 12",
             "vkQueueSubmit: VK_ERROR_DEVICE_LOST (-4)\tframe 12"}};
        if (nativeRecords) for (String[] expect : natives) {
            File file = new File(folder, expect[0]);
            RendererFailure f = RendererFailure.read(file);
            check(f != null && f.kind.equals(expect[1]) && f.renderer.equals(expect[2]) && f.reason.equals(expect[3])
                && f.pid > 0 && f.time > 1700000000000L, "the native record parses: " + expect[0] + " " + (f == null ? null : f.reason));
            if (f == null) continue;
            check("start".equals(expect[1]) ? f.sincePresent == -1 : f.sincePresent >= 0, "since the first present: " + expect[0]);
            File copy = new File(folder, "java-" + expect[0]);
            RendererFailure.write(copy, f.pid, f.kind, f.renderer, f.time, f.sincePresent, expect[4]);
            check(Arrays.equals(Files.readAllBytes(copy.toPath()), Files.readAllBytes(file.toPath())),
                "the Java and the native writer agree byte for byte: " + expect[0]);
        }
        /* 2. The Java writer's record. */
        File own = new File(folder, "java-record.txt");
        RendererFailure.write(own, 4242, "lost", "vulkan-panvk", 1764000000000L, 1520, "first\nsecond\r\tthird");
        RendererFailure r = RendererFailure.read(own);
        check(r != null && r.pid == 4242 && RendererFailure.LOST.equals(r.kind) && "vulkan-panvk".equals(r.renderer)
            && r.time == 1764000000000L && r.sincePresent == 1520 && "first second  third".equals(r.reason), "Java record round trip");
        check(new String(Files.readAllBytes(own.toPath()), StandardCharsets.UTF_8).equals(
            RendererFailure.text(4242, "lost", "vulkan-panvk", 1764000000000L, 1520, "first\nsecond\r\tthird")), "Java text");
        check(RendererFailure.parse("garbage") == null && RendererFailure.parse(RendererFailure.HEADER + "\nkind=other\n") == null
            && RendererFailure.read(new File(folder, "absent.txt")) == null, "no record from other text");
        RendererFailure crlf = RendererFailure.parse(RendererFailure.HEADER + "\r\npid=5\r\nkind=start\r\nrenderer=gles\r\nreason=x\r\n");
        check(crlf != null && crlf.pid == 5 && "gles".equals(crlf.renderer) && "x".equals(crlf.reason) && crlf.sincePresent == -1,
            "a record with CR LF line ends");
        File big = new File(folder, "big.txt");
        Files.write(big.toPath(), new byte[5000]);
        check(RendererFailure.read(big) == null, "an oversized file is no record");

        /* 3. The window rule: "start" before the first frame; "lost" before it or within the window. */
        long window = 30000, time = 1764000000000L;
        RendererFailure start = new RendererFailure(1, "start", "vulkan", time, -1, "vkCreateInstance: -9");
        check(start.inRules(start.since(0, false), window), "did not start, before the first frame: offered");
        RendererFailure startLate = new RendererFailure(1, "start", "vulkan", time, 500, "swapchain");
        check(!startLate.inRules(startLate.since(0, true), window), "a start failure after the first frame: an ordinary crash");
        RendererFailure lostEarly = new RendererFailure(1, "lost", "vulkan", time, -1, "lost");
        check(lostEarly.inRules(lostEarly.since(0, false), window), "device lost before the first frame: offered");
        for (long[] c : new long[][] {{0, 1}, {29999, 1}, {30000, 1}, {30001, 0}, {600000, 0}}) {
            RendererFailure lost = new RendererFailure(1, "lost", "vulkan", time, c[0], "lost");
            check(lost.inRules(lost.since(0, true), window) == (c[1] == 1), "device lost " + c[0] + " ms after the first frame");
        }
        RendererFailure late = new RendererFailure(1, "lost", "vulkan", time, 30001, "lost");
        check(late.inRules(late.since(0, true), 45000), "a port's own window (renderers.failureWindowSeconds 45)");
        check(!new RendererFailure(1, "lost", "vulkan", time, 1, "lost").inRules(1, 0)
            && new RendererFailure(1, "lost", "vulkan", time, 0, "lost").inRules(0, 0), "window 0: only up to the first frame");
        RendererFailure unmeasured = new RendererFailure(1, "lost", "vulkan", time, -1, "lost");
        check(unmeasured.since(time - 10000, true) == 10000 && unmeasured.inRules(unmeasured.since(time - 10000, true), window),
            "the writer saw no present: the first frame's wall time from Launch.firstFrame decides (inside)");
        check(!unmeasured.inRules(unmeasured.since(time - 45000, true), window), "... and after the window: a crash");
        check(unmeasured.since(time + 5000, true) == -1, "a first frame recorded after the failure: before it");
        check(unmeasured.since(0, true) == RendererFailure.UNKNOWN && !unmeasured.inRules(RendererFailure.UNKNOWN, window)
            && !start.inRules(start.since(0, true), window), "a first frame of unknown time (native journal only): not offered");

        /* 4. The last start's record: this build, this process, written after the start; renderer from the launch. */
        File dir = new File(folder, "state");
        dir.mkdirs();
        Launch.recordStart(dir, "game", "10:1", "vulkan-turnip");
        Properties launch = State.read(dir, State.launch("game"));
        check(RendererFailure.last(dir, "game", launch, "10:1", false, window) == null, "no record: an ordinary end or crash");
        RendererFailure.write(RendererFailure.file(dir, "game"), 77, "lost", "", System.currentTimeMillis(), -1, "VK_ERROR_DEVICE_LOST");
        RendererFailure found = RendererFailure.last(dir, "game", launch, "10:1", false, window);
        check(found != null && found.inRules && !found.answered && "vulkan-turnip".equals(found.renderer),
            "the launch names the renderer as started");
        check(RendererFailure.last(dir, "game", launch, "11:2", false, window) == null, "another build's start says nothing");
        State.update(dir, State.launch("game"), values -> values.setProperty("pid", "78"));
        check(RendererFailure.last(dir, "game", State.read(dir, State.launch("game")), "10:1", false, window) == null,
            "another process's record is not this start's");
        State.update(dir, State.launch("game"), values -> values.setProperty("pid", "77"));
        State.update(dir, State.launch("game"), values -> values.setProperty("reachedTime", Long.toString(System.currentTimeMillis() - 60000)));
        found = RendererFailure.last(dir, "game", State.read(dir, State.launch("game")), "10:1", true, window);
        check(found != null && !found.inRules, "a device loss a minute after the first frame: outside the rules");
        check("renderer failure: VK_ERROR_DEVICE_LOST".equals(found.summary()), "the crash line names the cause: " + found.summary());
        State.update(dir, State.launch("game"), values -> { values.remove("reachedTime"); values.setProperty(RendererFailure.ANSWERED, "1"); });
        found = RendererFailure.last(dir, "game", State.read(dir, State.launch("game")), "10:1", false, window);
        check(found != null && found.inRules && found.answered, "an answered offer is not repeated");
        check(RendererFailure.file(dir, "game").setLastModified(State.getLong(launch, "time", 0) - 900)
            && RendererFailure.last(dir, "game", State.read(dir, State.launch("game")), "10:1", false, window) != null,
            "a file time a tick behind the start's clock (coarse kernel timestamps, the realme RMX3851) is this start's");
        RendererFailure.write(RendererFailure.file(dir, "game"), 77, "lost", "", State.getLong(launch, "time", 0) - 60000, -1, "old");
        check(RendererFailure.last(dir, "game", State.read(dir, State.launch("game")), "10:1", false, window) == null,
            "a record whose own time is before the start is not its");
        check(RendererFailure.file(dir, "game").setLastModified(State.getLong(launch, "time", 0) - 10000)
            && RendererFailure.last(dir, "game", State.read(dir, State.launch("game")), "10:1", false, window) == null,
            "a record older than the start is not its");
        Launch.recordStart(dir, "game", "10:1", "gles");
        check(!RendererFailure.file(dir, "game").exists(), "a new start removes the record");

        /* 5. The next available renderer. */
        Spec.Mode gles = mode("gles", "opengl"), vk = mode("vulkan", "native_vulkan"), turnip = mode("vulkan-turnip", "turnip"),
            panvk = mode("vulkan-panvk", "panvk");
        List<Renderers.Status> all = Arrays.asList(row(gles, true), row(vk, true), row(turnip, true), row(panvk, true));
        check("vulkan".equals(id(Renderers.next(all, "gles"))) && "vulkan-turnip".equals(id(Renderers.next(all, "vulkan")))
            && "vulkan-panvk".equals(id(Renderers.next(all, "vulkan-turnip"))), "the next row in the list's order");
        check("gles".equals(id(Renderers.next(all, "vulkan-panvk"))), "after the last row: the first (wrap)");
        List<Renderers.Status> some = Arrays.asList(row(gles, true), row(vk, false), row(turnip, true), row(panvk, false));
        check("vulkan-turnip".equals(id(Renderers.next(some, "gles"))) && "gles".equals(id(Renderers.next(some, "vulkan-turnip"))),
            "rows unavailable here are skipped, also across the wrap");
        check("vulkan-turnip".equals(id(Renderers.next(some, "vulkan"))), "an unavailable failed row still has a next one");
        List<Renderers.Status> alone = Arrays.asList(row(gles, true), row(vk, false), row(turnip, false), row(panvk, false));
        check(Renderers.next(alone, "gles") == null, "none left: nothing offered");
        check(Renderers.next(Collections.singletonList(row(gles, true)), "gles") == null
            && Renderers.next(Collections.<Renderers.Status>emptyList(), "gles") == null, "the failed renderer is never offered again");
        check("vulkan-panvk".equals(id(Renderers.next(all, "turnip"))) && "vulkan-turnip".equals(id(Renderers.next(all, "native_vulkan")))
            && Renderers.next(Collections.singletonList(row(vk, true)), "native_vulkan") == null,
            "an earlier id (alias) of the failed mode names its row");
        check("gles".equals(id(Renderers.next(all, "dxvk"))), "an id of no row: the first available row");

        /* 6. A saved choice that can no longer run here: switched to a working renderer (owner, 24 Nov 2026). */
        List<Renderers.Status> lostPanvk = Arrays.asList(row(gles, true), row(vk, true), row(turnip, false), row(panvk, false));
        check("vulkan".equals(id(Renderers.replacement(lostPanvk, "vulkan-panvk", "vulkan", true))),
            "the default renderer when it is confirmed here");
        check("gles".equals(id(Renderers.replacement(Arrays.asList(row(gles, true), row(vk, false), row(turnip, false), row(panvk, false)),
            "vulkan-panvk", "vulkan", true))), "else the first confirmed row of the list");
        check(Renderers.replacement(lostPanvk, "vulkan-panvk", "vulkan", false) == null,
            "no switch before a final verdict (the driver check runs or has not reported)");
        check(Renderers.replacement(lostPanvk, "vulkan", "vulkan", true) == null, "a choice that still runs stays");
        check(Renderers.replacement(lostPanvk, "dxvk", "vulkan", true) == null, "an id of no row is left to effective()");
        List<Renderers.Status> unconfirmed = Arrays.asList(new Renderers.Status(gles, true, false, "unchecked"), row(vk, false),
            row(turnip, false), row(panvk, false));
        check(Renderers.replacement(unconfirmed, "vulkan", "gles", true) == null,
            "nothing confirmed left: no switch (the card's note names the problem)");
        check("gles".equals(id(Renderers.replacement(Arrays.asList(row(gles, true), row(vk, false)), "vulkan", "vulkan", true))),
            "an unavailable default is not 'switched' to itself");
        System.out.println(checks + " renderer failure checks, " + failures + " failed");
        System.exit(failures == 0 ? 0 : 1);
    }
}
'''


def java_checks(root, folder, native):
    work = folder / "renderer-failure-java"
    classes = work / "classes"
    classes.mkdir(parents=True)
    check = work / "RendererFailureCheck.java"
    check.write_text(CHECK, encoding="utf-8")
    jar = android_jar()
    sources = sorted((root / "android/src/port/launcher").glob("*.java")) + [check]
    subprocess.run([tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-cp", str(jar), "-d", str(classes),
                    *map(str, sources)], check=True)
    result = subprocess.run([tool("java"), "-Xmx128m", "-cp", os.pathsep.join([str(classes), str(jar)]),
                             "port.launcher.RendererFailureCheck", str(folder), "native" if native else "java"])
    return result.returncode == 0


OFFER = r'''
import java.util.*;
class Texts {
    static final int PLAY=1,RENDERER=2,TEXTURES=3,OK=24,CANCEL=23,RF_TITLE=236,RF_START=237,RF_LOST=238,RF_DETAIL=239,
        RF_OFFER=240,RF_NONE=241,RF_START_WITH=242;
    static String t(Object c,int id){return "#"+id;}
    static String fmt(Object c,int id,Object... a){return "#"+id+Arrays.toString(a);}
}
class Spec {
    static class Mode {final String id;Mode(String id){this.id=id;}}
    static class Distribution {String id="game";}
    final Map<String,Mode> modes=new HashMap<>();
    Mode mode(String id){return modes.get(id);}
}
class RendererFailure {
    static final String LOST="lost";
    String kind="start",renderer="vulkan",reason="vkCreateDevice: VK_ERROR_INITIALIZATION_FAILED";
    static RendererFailure pending;static int answered;
    static RendererFailure pending(Object c,Spec s,Spec.Distribution d){return pending;}
    static void answered(Object c,Spec.Distribution d){answered++;pending=null;}
}
class Renderers {
    static class Status {final Spec.Mode mode;final boolean available;Status(Spec.Mode m,boolean a){mode=m;available=a;}}
    static Status next;static String asked;static final List<String> chosen=new ArrayList<>();
    static Status next(List<Status> statuses,String failed){asked=failed;return next;}
    static void choose(Object c,Spec.Distribution d,Object hooks,String id){chosen.add(d.id+":"+id);}
}
class Work {static boolean busy;static boolean busy(){return busy;}}
class Probe {static boolean running;static boolean running(Object c){return running;}}
class Builder {
    interface Click {void onClick(Object dialog,int which);}
    interface Cancel {void onCancel(Object dialog);}
    String title,message;final Map<String,Runnable> buttons=new LinkedHashMap<>();Runnable back;
    Builder setTitle(String t){title=t;return this;}
    Builder setMessage(String m){message=m;return this;}
    Builder setPositiveButton(String label,Click c){buttons.put("+"+label,()->c.onClick(null,-1));return this;}
    Builder setNegativeButton(String label,Click c){buttons.put("-"+label,()->c.onClick(null,-2));return this;}
    Builder setOnCancelListener(Cancel c){back=()->c.onCancel(null);return this;}
    void press(String label){Runnable r=buttons.get(label);if(r==null)throw new AssertionError(label+" not in "+buttons.keySet());r.run();}
}
class Ui {final List<Builder> shown=new ArrayList<>();Builder dialog(){return new Builder();}Object show(Builder b){shown.add(b);return b;}}
public class FailureOfferCheck {
    boolean initializing,scanningFiles,autoLaunchPending=true,playRequestedPending,finishAfterLaunch,hyperosPending,rendererFailureShowing,focus=true;
    Object gpu=new Object(),hooks;String busy;Spec spec=new Spec();Spec.Distribution selected=new Spec.Distribution();Ui ui=new Ui();
    int autoCalls,requestedCalls;final List<String> played=new ArrayList<>();final List<Integer> refreshed=new ArrayList<>();
    boolean needsGpu(Spec.Distribution d){return true;}
    boolean hasWindowFocus(){return focus;}
    boolean isFinishing(){return false;}
    boolean hyperOsTip(){return false;}
    boolean autoLaunch(){++autoCalls;return false;}
    void playRequested(){++requestedCalls;}
    List<Renderers.Status> rendererStatuses(Spec.Distribution d){return new ArrayList<>();}
    String rendererTitle(Spec.Mode m){return "Title("+m.id+")";}
    void refresh(int... sections){for(int s:sections)refreshed.add(s);}
    void play(Spec.Distribution d){played.add(d.id);}
''' + "%METHODS%" + r'''
    static FailureOfferCheck start(String kind,Renderers.Status next){
        Work.busy=false;Probe.running=false;Renderers.chosen.clear();Renderers.asked=null;RendererFailure.answered=0;
        RendererFailure f=new RendererFailure();f.kind=kind;RendererFailure.pending=f;Renderers.next=next;
        FailureOfferCheck c=new FailureOfferCheck();
        for(String id:new String[]{"gles","vulkan","vulkan-turnip"})c.spec.modes.put(id,new Spec.Mode(id));
        c.spec.modes.put("native_vulkan",c.spec.modes.get("vulkan"));
        return c;
    }
    public static void main(String[] args){
        FailureOfferCheck c=start("start",null);RendererFailure.pending=null;
        assert !c.rendererFailureOffer()&&c.ui.shown.isEmpty() : "an ordinary crash: no offer";
        c.launchWhenReady();assert c.autoCalls==1&&c.ui.shown.isEmpty() : "an ordinary crash goes on as before";

        Spec.Mode gles=new Spec.Mode("gles");
        c=start("start",new Renderers.Status(gles,true));c.focus=false;
        assert !c.launchWhenReady()&&c.ui.shown.isEmpty()&&c.autoCalls==0 : "waits for the focus and holds the automatic start";
        c.focus=true;Work.busy=true;assert c.rendererFailureOffer()&&c.ui.shown.isEmpty() : "not during work";
        Work.busy=false;Probe.running=true;assert c.rendererFailureOffer()&&c.ui.shown.isEmpty() : "the driver check decides the next renderer";
        Probe.running=false;c.gpu=null;assert c.rendererFailureOffer()&&c.ui.shown.isEmpty() : "the GPU decides it as well";
        c.gpu=new Object();c.busy="reading";assert c.rendererFailureOffer()&&c.ui.shown.isEmpty();c.busy=null;
        assert !c.launchWhenReady()&&c.ui.shown.size()==1&&c.autoCalls==0 : "then the offer, before the automatic start";
        Builder d=c.ui.shown.get(0);
        assert "#236".equals(d.title) : d.title;
        assert d.message.contains("#237[Title(vulkan)]")&&d.message.contains("#239[vkCreateDevice: VK_ERROR_INITIALIZATION_FAILED]")
            &&d.message.contains("#240[Title(gles)]") : "the failed renderer's title, the reason, the next renderer: "+d.message;
        assert d.buttons.keySet().equals(new LinkedHashSet<>(Arrays.asList("+#242[Title(gles)]","-#23"))) : d.buttons.keySet();
        assert "vulkan".equals(Renderers.asked) : "the next row after the failed one";
        assert c.rendererFailureOffer()&&c.ui.shown.size()==1 : "one dialog at a time";
        d.press("+#242[Title(gles)]");
        assert Renderers.chosen.equals(Arrays.asList("game:gles"))&&c.played.equals(Arrays.asList("game"))
            : "the choice is saved for the distribution and the normal Play path starts once";
        assert RendererFailure.answered==1&&!c.rendererFailureShowing&&!c.autoLaunchPending&&!c.rendererFailureOffer()
            : "answered: not offered again";

        c=start("start",new Renderers.Status(gles,true));c.rendererFailureOffer();c.ui.shown.get(0).press("-#23");
        assert Renderers.chosen.isEmpty()&&c.played.isEmpty()&&RendererFailure.answered==1&&!c.rendererFailureShowing
            : "Cancel changes nothing and starts nothing";
        c=start("start",new Renderers.Status(gles,true));c.rendererFailureOffer();c.ui.shown.get(0).back.run();
        assert Renderers.chosen.isEmpty()&&c.played.isEmpty()&&RendererFailure.answered==1 : "back is Cancel";

        c=start("lost",null);c.rendererFailureOffer();d=c.ui.shown.get(0);
        assert d.message.contains("#238[Title(vulkan)]")&&d.message.contains("#241")&&!d.message.contains("#240")
            : "device lost, nothing left: "+d.message;
        assert d.buttons.keySet().equals(Collections.singleton("+#24")) : "only OK when no renderer is left: "+d.buttons.keySet();
        d.press("+#24");assert Renderers.chosen.isEmpty()&&c.played.isEmpty()&&RendererFailure.answered==1;

        c=start("start",new Renderers.Status(new Spec.Mode("vulkan-turnip"),true));RendererFailure.pending.renderer="native_vulkan";
        c.rendererFailureOffer();d=c.ui.shown.get(0);
        assert d.message.contains("#237[Title(vulkan)]")&&"native_vulkan".equals(Renderers.asked) : "an earlier id shows the mode's title";
        d.press("+#242[Title(vulkan-turnip)]");assert Renderers.chosen.equals(Arrays.asList("game:vulkan-turnip"));
        c=start("start",new Renderers.Status(gles,true));RendererFailure.pending.renderer="dxvk";
        c.rendererFailureOffer();assert c.ui.shown.get(0).message.contains("#237[dxvk]") : "a mode no longer in port.json: its id";
        System.out.println("PASS renderer failure offer: dialog with the failed renderer, reason and next renderer, the choice saved and one start, Cancel/back/OK change nothing, no dialog for an ordinary crash, waits for focus, work, GPU and driver check");
    }
}
'''


def offer_checks(root, folder):
    source = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    methods = "\n".join(method(source, name) for name in (
        "private boolean launchWhenReady(", "private boolean rendererFailureOffer(", "private void showRendererFailure(",
        "private void answerRendererFailure("))
    methods = methods.replace("android.app.AlertDialog.Builder", "Builder")
    work = folder / "renderer-failure-offer"
    work.mkdir()
    path = work / "FailureOfferCheck.java"
    path.write_text(OFFER.replace("%METHODS%", methods), encoding="utf-8")
    subprocess.run([tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(work), str(path)], check=True)
    subprocess.run([tool("java"), "-ea", "-cp", str(work), "FailureOfferCheck"], check=True)
    # The places that must not show a crash report or start anything for this case.
    distributions = method(source, "private void refreshDistributions(")
    assert "RendererFailure.last(this, spec, d)" in distributions and "Texts.RF_NOTE" in distributions
    assert distributions.index("rendererFailure.inRules") < distributions.index("else if (failed != null)"), \
        "inside the rules the note replaces the 'did not reach the menu' report"
    launch = (root / "android/src/port/launcher/Launch.java").read_text(encoding="utf-8")
    last_exit = method(launch, "static String lastExit(")
    assert last_exit.index("failure.summary()") < last_exit.index('getProperty("exit")'), "lastExit names the renderer failure first"
    assert "RendererFailure.file(dir, distribution).delete()" in method(launch, "static void recordStart(")
    assert 'set("PORT_RENDERER_FAILURE"' in method(launch, "private void environment(")
    failed = method(launch, "public static void rendererFailed(")
    assert failed.index("RendererFailure.write(") < failed.index("openLauncher(") < failed.index("killProcess"), failed
    return True


def spec_checks(root):
    sys.path.insert(0, str(root / "tools"))
    import launcher
    spec = json.loads((root / "examples/homm5.port.json").read_text(encoding="utf-8"))
    for seconds in (0, 30, 45, 600):
        launcher.validate(dict(spec, renderers=dict(spec["renderers"], failureWindowSeconds=seconds)))
    for seconds in (-1, 601, 1.5, "30", True, None):
        try:
            launcher.validate(dict(spec, renderers=dict(spec["renderers"], failureWindowSeconds=seconds)))
            raise AssertionError("failureWindowSeconds must be refused: " + repr(seconds))
        except launcher.SpecError as failure:
            assert "renderers.failureWindowSeconds" in str(failure), failure


def check(root, folder):
    native = native_records(root, folder)
    ok = ndk_checks(root, folder)
    ok &= java_checks(root, folder, native)
    ok &= offer_checks(root, folder)
    spec_checks(root)
    print("PASS renderer failure policy: native and Java records, window rule, next renderer, offer, port.json window", flush=True)
    return ok


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-renderer-failure-") as temporary:
        sys.exit(0 if check(Path(__file__).resolve().parents[1], Path(temporary)) else 1)
