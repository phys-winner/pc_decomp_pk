"""The HyperOS tip (port.json "app.hyperosNotice"): its port.json check and manifest queries, the way
into Game Turbo (HyperOs.java against small Android stand-ins) and when LauncherActivity offers the tip
(its production methods with a small JVM view model)."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from xml.etree import ElementTree

SECURITY = '<package android:name="com.miui.securitycenter" />'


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


def spec_checks(root, folder):
    sys.path.insert(0, str(root / "tools"))
    import launcher
    spec = json.loads((root / "examples/homm5.port.json").read_text(encoding="utf-8"))
    assert "hyperosNotice" not in spec["app"] and "gameModeNotice" not in spec["app"], "the example keeps the default"
    for key in ("hyperosNotice", "gameModeNotice"):
        for value in (True, False):
            launcher.validate(dict(spec, app=dict(spec["app"], **{key: value})))
        for value in ("true", 1, 0, None, [], {}):
            try:
                launcher.validate(dict(spec, app=dict(spec["app"], **{key: value})))
                raise AssertionError(key + " must be a boolean: " + repr(value))
            except launcher.SpecError as failure:
                assert "app." + key in str(failure), failure
    manifest = """<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="org.example.port"
    android:versionCode="1" android:versionName="0.1">
  <uses-sdk android:minSdkVersion="30" android:targetSdkVersion="37" />
  <!-- launcher:manifest -->
  <application android:label="Example">
    <!-- launcher:application -->
    <activity android:name="org.example.port.GameActivity" android:exported="true" />
  </application>
</manifest>
"""
    package = "org.example.port.launcher"
    on = launcher.expand_manifest(manifest, spec, package)
    off = launcher.expand_manifest(manifest, dict(spec, app=dict(spec["app"], gameModeNotice=False)), package)
    legacy = launcher.expand_manifest(manifest, dict(spec, app=dict(spec["app"], hyperosNotice=False)), package)
    explicit = launcher.expand_manifest(manifest, dict(spec, app=dict(spec["app"], gameModeNotice=True)), package)
    assert on == explicit == legacy, "the tip is on by default; the old hyperosNotice key no longer decides"
    tools = [SECURITY, '<package android:name="com.samsung.android.game.gamehome" />', '<package android:name="com.oplus.games" />']
    stripped = on
    for line in tools:
        assert on.count(line) == 1 and line not in off, line
        stripped = stripped.replace("    " + line + "\n", "")
    assert stripped == off, "the tip adds only the packages of the vendors' game tools"
    queries = ElementTree.fromstring(on.encode("utf-8")).find("queries")
    names = [p.get("{http://schemas.android.com/apk/res/android}name") for p in queries.findall("package")]
    assert names[-3:] == ["com.miui.securitycenter", "com.samsung.android.game.gamehome", "com.oplus.games"] and len(names) == 5, names
    prepared = launcher.prepare
    spec_path = folder / "hyperos.port.json"
    spec_path.write_text(json.dumps(spec), encoding="utf-8")
    manifest_path = folder / "HyperOsManifest.xml"
    manifest_path.write_text(manifest, encoding="utf-8")
    result = prepared(spec_path, manifest_path, folder / "prepared-hyperos")
    assert SECURITY in Path(result["manifest"]).read_text(encoding="utf-8")
    assert any(Path(p).name == "HyperOs.java" for p in result["sources"]), "HyperOs is rendered into the game's package"


ANDROID = {
    "android/content/Context.java": """package android.content;
public class Context {
    public final android.content.pm.PackageManager packages = new android.content.pm.PackageManager();
    public final java.util.Set<String> granted = new java.util.HashSet<>();
    public android.content.pm.PackageManager getPackageManager() { return packages; }
    public int checkSelfPermission(String permission) {
        return granted.contains(permission) ? android.content.pm.PackageManager.PERMISSION_GRANTED : android.content.pm.PackageManager.PERMISSION_DENIED;
    }
}""",
    "android/app/Activity.java": """package android.app;
import android.content.Intent;
import java.util.*;
public class Activity extends android.content.Context {
    public final List<Intent> started = new ArrayList<>();
    public final Deque<RuntimeException> failures = new ArrayDeque<>();
    public void startActivity(Intent intent) {
        started.add(intent);
        RuntimeException failure = failures.poll();
        if (failure != null) throw failure;
    }
}""",
    "android/content/Intent.java": """package android.content;
import java.util.*;
public class Intent {
    public static final int FLAG_ACTIVITY_NEW_TASK = 0x10000000;
    public String action, pkg, component;
    public int flags;
    public final Map<String, String> extras = new HashMap<>();
    public Intent() { }
    public Intent(String action) { this.action = action; }
    public Intent setPackage(String pkg) { this.pkg = pkg; return this; }
    public Intent putExtra(String key, String value) { extras.put(key, value); return this; }
    public Intent addFlags(int flags) { this.flags |= flags; return this; }
    public Intent setClassName(String pkg, String name) { component = pkg + "/" + name; return this; }
}""",
    "android/content/ActivityNotFoundException.java": """package android.content;
public class ActivityNotFoundException extends RuntimeException { }""",
    "android/content/pm/PackageManager.java": """package android.content.pm;
public class PackageManager {
    public static final int PERMISSION_GRANTED = 0, PERMISSION_DENIED = -1;
    public android.content.Intent launch;
    public String asked;
    /** By the intent's component, else its action; an absent key does not resolve. */
    public final java.util.Map<String, ResolveInfo> resolved = new java.util.HashMap<>();
    public android.content.Intent getLaunchIntentForPackage(String pkg) { asked = pkg; return launch; }
    public ResolveInfo resolveActivity(android.content.Intent intent, int flags) {
        return resolved.get(intent.component != null ? intent.component : intent.action);
    }
}""",
    "android/content/pm/ResolveInfo.java": """package android.content.pm;
public class ResolveInfo { public ActivityInfo activityInfo; }""",
    "android/content/pm/ActivityInfo.java": """package android.content.pm;
public class ActivityInfo {
    public String name, permission;
    public boolean exported = true;
    public ActivityInfo(String name, String permission) { this.name = name; this.permission = permission; }
}""",
    "android/os/Build.java": """package android.os;
public class Build {
    public static String MANUFACTURER = "Xiaomi";
    public static class VERSION { public static String INCREMENTAL = "OS3.0.3.0.WNLRUXM"; }
}""",
    "android/util/Log.java": """package android.util;
public final class Log { public static int w(String tag, String message) { return 0; } }""",
    "port/launcher/State.java": """package port.launcher;
final class State {
    static final String CHOICES = "choices";
    static final java.util.Properties values = new java.util.Properties();
    static String get(android.content.Context c, String name, String key, String fallback) {
        assert CHOICES.equals(name); return values.getProperty(key, fallback);
    }
    static boolean put(android.content.Context c, String name, String key, String value) {
        assert CHOICES.equals(name); if (value == null) values.remove(key); else values.setProperty(key, value); return true;
    }
}""",
    "port/launcher/Spec.java": """package port.launcher;
final class Spec { boolean hyperosNotice = true; }""",
    "port/launcher/HyperOsCheck.java": """package port.launcher;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
public class HyperOsCheck {
    static final String ACTION = "com.miui.gamebooster.action.ACCESS_MAINACTIVITY", APP = "com.miui.securitycenter";
    public static void main(String[] args) {
        Activity first = new Activity();
        assert HyperOs.open(first) && first.started.size() == 1;
        Intent add = first.started.get(0);
        assert ACTION.equals(add.action) && APP.equals(add.pkg) && add.component == null : "Game Turbo by its exported action";
        assert "00009".equals(add.extras.get("track_gamebooster_enter_way")) && add.extras.size() == 1 : "the list for adding games";
        assert (add.flags & Intent.FLAG_ACTIVITY_NEW_TASK) != 0 : "Game Turbo opens in its own task";
        Activity later = new Activity();
        later.failures.add(new ActivityNotFoundException());
        later.failures.add(new SecurityException("not allowed"));
        later.failures.add(new ActivityNotFoundException());
        Intent launch = new Intent("android.intent.action.MAIN");
        later.packages.launch = launch;
        assert HyperOs.open(later) && later.started.size() == 4 : "every step is tried in order";
        Intent main = later.started.get(1), screen = later.started.get(2);
        assert ACTION.equals(main.action) && APP.equals(main.pkg) && main.extras.isEmpty() : "then Game Turbo's own start";
        assert screen.action == null && (APP + "/com.miui.gamebooster.ui.GameBoosterMainActivity").equals(screen.component)
            : "then its exported main screen";
        assert later.started.get(3) == launch && APP.equals(later.packages.asked) : "then the Security app itself";
        Activity none = new Activity();
        for (int i = 0; i < 3; ++i) none.failures.add(new ActivityNotFoundException());
        assert !HyperOs.open(none) && none.started.size() == 3 : "without the Security app nothing opens and nothing throws";
        Activity denied = new Activity();
        for (int i = 0; i < 4; ++i) denied.failures.add(new SecurityException("denied"));
        denied.packages.launch = new Intent("android.intent.action.MAIN");
        assert !HyperOs.open(denied) && denied.started.size() == 4 : "a refused launch intent is caught as well";
        Spec spec = new Spec();
        assert HyperOs.due(first, spec) : "HyperOS, the port asks, the player did not turn it off";
        HyperOs.never(first, true);
        assert "1".equals(State.values.getProperty("hyperos.notice.never")) && !HyperOs.due(first, spec) && HyperOs.never(first);
        HyperOs.never(first, false);
        assert !State.values.containsKey("hyperos.notice.never") && HyperOs.due(first, spec) : "the About switch turns it on again";
        spec.hyperosNotice = false;
        assert !HyperOs.due(first, spec) : "ports without hyperosNotice never offer it";
        spec.hyperosNotice = true;
        android.os.Build.VERSION.INCREMENTAL = "V14.0.5.0.TMRMIXM";
        assert !HyperOs.due(first, spec) : "MIUI is not HyperOS";
        android.os.Build.VERSION.INCREMENTAL = "OS2.0.1.0.VNCCNXM";
        android.os.Build.MANUFACTURER = "XIAOMI";
        assert HyperOs.due(first, spec);
        /* The other vendors: detection by the manufacturer, their own tool and words, one launch intent. */
        String os = "OS3.0.3.0.WNLRUXM";
        assert HyperOs.vendor("samsung", "S938BXXU1AYA1") == HyperOs.SAMSUNG && HyperOs.vendor("realme", "x") == HyperOs.OPLUS
            && HyperOs.vendor("OPPO", "x") == HyperOs.OPLUS && HyperOs.vendor("OnePlus", "x") == HyperOs.OPLUS
            && HyperOs.vendor("vivo", "x") == HyperOs.VIVO && HyperOs.vendor("iQOO", "x") == HyperOs.VIVO
            && HyperOs.vendor("HONOR", "x") == HyperOs.HONOR : "vendors by manufacturer, any case";
        assert HyperOs.vendor("Google", os) == HyperOs.NONE && HyperOs.vendor("HUAWEI", "x") == HyperOs.NONE
            && HyperOs.vendor(null, os) == HyperOs.NONE && HyperOs.vendor("Xiaomi", "V14.0.5.0.TMRMIXM") == HyperOs.NONE
            && HyperOs.vendor("Xiaomi", os) == HyperOs.XIAOMI : "no tip elsewhere";
        String[] names = {null, "Game Turbo", "Gaming Hub", "Game Assistant", "Ultra Game Mode", "Game Manager"};
        for (int vendor = HyperOs.XIAOMI; vendor <= HyperOs.HONOR; ++vendor)
            for (int column = 0; column <= 8; ++column) {
                String advice = HyperOs.advice(vendor, column);
                assert !advice.isEmpty() && advice.endsWith(".") : "advice " + vendor + "/" + column;
                for (int other = HyperOs.XIAOMI; other <= HyperOs.HONOR; ++other) {
                    String toolName = other == HyperOs.OPLUS ? HyperOs.tool(other, column) : names[other];
                    boolean named = advice.contains(toolName) || other == HyperOs.OPLUS &&
                        (advice.contains("Asystenta gier") || advice.contains("Herního asistenta"));
                    assert named == (other == vendor) : "only the device's own tool is named: " + vendor + "/" + column + "/" + other;
                }
                assert (column == 0 || column == 8) == advice.equals(HyperOs.advice(vendor, 0))
                    : "all eight language columns are supported; an unknown language reads English";
            }
        assert "Мастер игр".equals(HyperOs.tool(HyperOs.OPLUS, 1)) && "Gaming Hub".equals(HyperOs.tool(HyperOs.SAMSUNG, 2))
            && HyperOs.tool(HyperOs.VIVO, 0) == null && HyperOs.tool(HyperOs.HONOR, 0) == null : "a button only with a known way in";
        assert "realme UI".equals(HyperOs.system(HyperOs.OPLUS, "realme")) && "OxygenOS".equals(HyperOs.system(HyperOs.OPLUS, "OnePlus"))
            && "ColorOS".equals(HyperOs.system(HyperOs.OPLUS, "OPPO")) && "One UI".equals(HyperOs.system(HyperOs.SAMSUNG, "samsung"));
        android.os.Build.MANUFACTURER = "samsung";
        android.os.Build.VERSION.INCREMENTAL = "S938BXXU1AYA1";
        assert HyperOs.due(first, spec) : "One UI gets the tip";
        Activity galaxy = new Activity();
        assert !HyperOs.open(galaxy) && galaxy.started.isEmpty() && "com.samsung.android.game.gamehome".equals(galaxy.packages.asked)
            : "without Gaming Hub nothing opens";
        galaxy.packages.launch = new Intent("android.intent.action.MAIN");
        assert HyperOs.open(galaxy) && galaxy.started.size() == 1 && galaxy.started.get(0) == galaxy.packages.launch;
        android.os.Build.MANUFACTURER = "realme";
        Activity gt = new Activity();
        gt.packages.launch = new Intent("android.intent.action.MAIN");
        assert HyperOs.open(gt) && gt.started.size() == 1 && "com.oplus.games.action.desktop.space.main".equals(gt.started.get(0).action)
            && "com.oplus.games".equals(gt.started.get(0).pkg) && gt.packages.asked == null : "Game Assistant by its exported action";
        gt.failures.add(new ActivityNotFoundException());
        assert HyperOs.open(gt) && gt.started.size() == 3 && gt.started.get(2) == gt.packages.launch && "com.oplus.games".equals(gt.packages.asked)
            : "then by its launch intent";
        /* Game Assistant 10.39.22 (realme UI 7): the desktop action resolves to an activity that
           demands oppo.permission.OPPO_COMPONENT_SAFE. It is skipped, not started and refused. */
        String desk = "com.oplus.games.action.desktop.space.main", safe = "oppo.permission.OPPO_COMPONENT_SAFE";
        Activity guarded = new Activity();
        guarded.packages.launch = new Intent("android.intent.action.MAIN");
        android.content.pm.ResolveInfo jump = new android.content.pm.ResolveInfo();
        jump.activityInfo = new android.content.pm.ActivityInfo("business.module.desktop.JumpSpaceActivity", safe);
        guarded.packages.resolved.put(desk, jump);
        String refusal = HyperOs.refusal(guarded, new Intent(desk));
        assert refusal != null && refusal.contains(safe) && refusal.contains("JumpSpaceActivity") : "the refusal names the activity and the permission";
        assert HyperOs.open(guarded) && guarded.started.size() == 1 && guarded.started.get(0) == guarded.packages.launch
            : "a guarded way in is skipped and the launch intent opens the tool";
        guarded.granted.add(safe);
        assert HyperOs.refusal(guarded, new Intent(desk)) == null && HyperOs.open(guarded) && guarded.started.size() == 2
            && desk.equals(guarded.started.get(1).action) : "with the permission the desktop action is used";
        jump.activityInfo.permission = null;
        jump.activityInfo.exported = false;
        assert HyperOs.refusal(guarded, new Intent(desk)) != null && HyperOs.open(guarded) && guarded.started.size() == 3
            && guarded.started.get(2) == guarded.packages.launch : "an activity that is not exported is skipped";
        Activity unresolved = new Activity();
        assert HyperOs.refusal(unresolved, new Intent(desk)) == null && HyperOs.open(unresolved) && desk.equals(unresolved.started.get(0).action)
            : "a way that does not resolve is still tried (no package visibility needed)";
        android.os.Build.MANUFACTURER = "vivo";
        Activity vivo = new Activity();
        vivo.packages.launch = new Intent("android.intent.action.MAIN");
        assert HyperOs.due(first, spec) && !HyperOs.open(vivo) && vivo.started.isEmpty() && vivo.packages.asked == null : "text only";
        android.os.Build.MANUFACTURER = "Google";
        assert !HyperOs.due(first, spec) : "no tip on other systems";
        android.os.Build.MANUFACTURER = "XIAOMI";
        android.os.Build.VERSION.INCREMENTAL = "OS2.0.1.0.VNCCNXM";
        HyperOs.shown();
        assert !HyperOs.due(first, spec) : "once per launcher process";
        System.out.println("PASS HyperOS Game Turbo: add-games entry first, then Game Turbo, its main screen, the Security app; refusals caught; a way in guarded by a permission or not exported is skipped (Game Assistant 10.39); due once per process");
    }
}""",
}


def game_turbo_checks(root, folder):
    src = folder / "hyperos-src"
    for name, text in ANDROID.items():
        path = src / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    shutil.copy(root / "android/src/port/launcher/HyperOs.java", src / "port/launcher/HyperOs.java")
    classes = folder / "hyperos-classes"
    classes.mkdir()
    subprocess.run([tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(classes),
                    *map(str, sorted(src.rglob("*.java")))], check=True)
    subprocess.run([tool("java"), "-ea", "-cp", str(classes), "port.launcher.HyperOsCheck"], check=True)


def tip_checks(root, folder):
    source = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    on_create = method(source, "@Override protected void onCreate(")
    assert re.search(r"hyperosPending = state != null \? state\.getBoolean\(\"hyperosPending\"\)\s*: "
                     r"!getIntent\(\)\.getBooleanExtra\(EXTRA_SHOW, false\) && !getIntent\(\)\.getBooleanExtra\(Launch\.EXTRA_PLAY, false\)"
                     r"\s*&& HyperOs\.due\(this, spec\);", on_create), "the tip is for a start from the icon only"
    assert 'state.putBoolean("hyperosPending", hyperosPending);' in method(source, "@Override protected void onSaveInstanceState(")
    shown = method(source, "private void showHyperOs(")
    assert "hooks.logFile(this, selected.id)" in shown and "setTextIsSelectable(true)" in shown
    assert "Texts.HYPEROS_LOG" in shown and "if (log != null && !log.isEmpty())" in shown, "no log paragraph without a path"
    assert "Texts.fmt(this, Texts.HYPEROS_WHY, system, HyperOs.advice(vendor, column))" in shown, "the device's own tool is named"
    assert "if (tool != null) dialog.setPositiveButton(" in shown, "no Open button without a known way in"
    for button, action in (("setPositiveButton(Texts.fmt(this, Texts.HYPEROS_OPEN, tool)", "hyperOsOpen(never.isChecked())"),
                           ("setNegativeButton(Texts.t(this, Texts.HYPEROS_CLOSE)", "hyperOsClosed(never.isChecked())")):
        assert re.search(re.escape(button) + r", \(dlg, w\) -> " + re.escape(action), shown), button
    assert "setOnCancelListener(dlg -> hyperOsClosed(never.isChecked()))" in shown, "back honours the check box as well"
    assert "setNeutralButton" not in shown, "two buttons: a third one stacks the bar, which a short landscape screen must scroll"
    assert "never.setText(Texts.t(this, Texts.HYPEROS_NEVER))" in shown and "content.addView(never, below)" in shown
    assert "content.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1))" in shown and ".setView(content)" in shown, \
        "the text scrolls in the space left, the check box stays in view"
    assert "ui.show(dialog)" in shown
    about = method(source, "private void refreshAbout(")
    assert "spec.hyperosNotice && HyperOs.vendor() != HyperOs.NONE" in about and "Texts.HYPEROS_SETTING" in about
    methods = "\n".join(method(source, name) for name in (
        "private boolean launchWhenReady(", "private boolean hyperOsTip(", "private void hyperOsClosed(",
        "private void hyperOsOpen(", "@Override public void onWindowFocusChanged(", "@Override public void onUserInteraction("))
    program = r'''
import java.util.*;
class Texts {static final int ABOUT=80;}
class Spec {static class Distribution {}}
class Work {static boolean busy;static boolean busy(){return busy;}}
class Storage {static boolean access=true;static boolean allFiles(Object c){return access;}}
class HyperOs {
    static boolean due=true,opens=true,never;static int shown,opened;
    static boolean due(Object c,Spec s){return due&&shown==0&&!never;}
    static void shown(){++shown;}
    static void never(Object c,boolean v){never=v;}
    static boolean open(Object c){++opened;return opens;}
}
class Activity {
    boolean focus=true,finishing;
    public void onWindowFocusChanged(boolean f){focus=f;}
    public void onUserInteraction(){}
    boolean hasWindowFocus(){return focus;}
    boolean isFinishing(){return finishing;}boolean isDestroyed(){return false;}
}
public class HyperOsTipCheck extends Activity {
    boolean initializing,scanningFiles,autoLaunchPending,playRequestedPending,finishAfterLaunch,hyperosPending,autoResult,filesNeeded;
    Spec.Distribution texturePlay; int autoCalls,requestedCalls,tips,failed,renderers;final List<Integer> refreshed=new ArrayList<>();
    Object gpu=new Object(),ui=new Object(),hooks;Spec spec=new Spec();String busy;Spec.Distribution selected=new Spec.Distribution();
    boolean needsGpu(Spec.Distribution d){return true;}boolean needsAllFiles(){return filesNeeded;}
    boolean autoLaunch(){++autoCalls;if(autoResult)finishAfterLaunch=true;return autoResult;}void playRequested(){++requestedCalls;}
    void showHyperOs(){++tips;}void hyperOsFailed(){++failed;}void checkRenderer(){++renderers;}
    int failureOffers;boolean rendererFailureOffer(){++failureOffers;return false;}
    void refresh(int... sections){for(int s:sections)refreshed.add(s);}
''' + methods + r'''
    static HyperOsTipCheck start(){
        HyperOs.shown=HyperOs.opened=0;HyperOs.never=false;HyperOs.due=true;HyperOs.opens=true;Work.busy=false;Storage.access=true;
        HyperOsTipCheck c=new HyperOsTipCheck();c.hyperosPending=true;c.autoLaunchPending=true;c.autoResult=true;return c;
    }
    public static void main(String[] args){
        HyperOsTipCheck c=start();c.initializing=true;
        assert !c.launchWhenReady()&&c.tips==0 : "not before the launcher is initialized";
        c.initializing=false;c.scanningFiles=true;
        assert !c.launchWhenReady()&&c.tips==0 : "wait for the asynchronous game file check";
        c.scanningFiles=false;c.gpu=null;
        assert !c.launchWhenReady()&&c.tips==0 : "nor before the driver check a GPU-dependent start waits for";
        c.gpu=new Object();
        assert !c.launchWhenReady()&&c.tips==1&&HyperOs.shown==1&&c.autoCalls==0&&c.autoLaunchPending : "before the automatic start";
        c.hyperOsClosed(false);
        assert c.autoCalls==1&&c.finishAfterLaunch&&c.tips==1 : "Close goes on with the automatic start";
        c=start();c.launchWhenReady();c.hyperOsClosed(true);
        assert HyperOs.never&&c.autoCalls==1&&c.refreshed.isEmpty() : "Don't show again is saved and the start goes on";
        c=start();c.autoResult=false;c.launchWhenReady();c.hyperOsClosed(true);
        assert c.refreshed.equals(Arrays.asList(Texts.ABOUT)) : "without a start the About switch shows the saved choice";
        c=start();c.playRequestedPending=true;c.launchWhenReady();c.hyperOsOpen(false);
        assert HyperOs.opened==1&&!c.autoLaunchPending&&!c.playRequestedPending&&c.failed==0&&!HyperOs.never&&c.refreshed.isEmpty()
            : "Open Game Turbo cancels the start";
        c.launchWhenReady();assert c.autoCalls==0&&c.requestedCalls==0 : "back from Game Turbo the player is in the launcher";
        c=start();c.launchWhenReady();c.hyperOsOpen(true);
        assert HyperOs.never&&HyperOs.opened==1&&!c.autoLaunchPending&&c.refreshed.equals(Arrays.asList(Texts.ABOUT))
            : "Open with Don't show again checked saves the choice and the About switch shows it";
        c=start();HyperOs.opens=false;c.launchWhenReady();c.hyperOsOpen(false);
        assert c.failed==1&&c.autoCalls==0 : "Game Turbo that cannot be opened is explained";
        c=start();c.focus=false;
        assert !c.launchWhenReady()&&c.tips==0&&c.autoCalls==0&&c.autoLaunchPending : "a window without focus holds the start for the tip";
        c.onWindowFocusChanged(true);
        assert c.tips==1&&c.autoCalls==0&&c.renderers==1 : "the tip follows the focus, the start still waits";
        c.hyperOsClosed(false);assert c.autoCalls==1;
        /* autoLaunch itself refuses during work and without file access (autoResult false). */
        c=start();c.autoResult=false;Work.busy=true;
        assert !c.launchWhenReady()&&c.tips==0&&c.autoCalls==1&&c.hyperosPending : "never during work; the start decides as before";
        Work.busy=false;c.onWindowFocusChanged(true);assert c.tips==1&&c.autoCalls==1 : "later, once idle";
        c=start();c.autoResult=false;c.filesNeeded=true;Storage.access=false;
        assert !c.launchWhenReady()&&c.tips==0&&c.hyperosPending : "after the file access request";
        c.onWindowFocusChanged(true);assert c.tips==0 : "not while access is still missing";
        Storage.access=true;c.onWindowFocusChanged(true);assert c.tips==1;
        c=start();c.busy="reading";c.launchWhenReady();assert c.tips==0&&c.hyperosPending;
        c=start();HyperOs.never=true;
        assert c.launchWhenReady()&&c.tips==0&&!c.hyperosPending&&c.autoCalls==1 : "turned off: the start goes as without the tip";
        c=start();c.hyperosPending=false;c.launchWhenReady();assert c.tips==0&&c.autoCalls==1 : "the game's own menu shows no tip";
        HyperOsTipCheck first=start();first.launchWhenReady();assert first.tips==1;
        HyperOsTipCheck second=new HyperOsTipCheck();second.hyperosPending=true;second.autoLaunchPending=true;second.autoResult=true;
        second.launchWhenReady();assert second.tips==0&&second.autoCalls==1 : "once per launcher process";
        c=start();c.onUserInteraction();c.launchWhenReady();c.hyperOsClosed(false);
        assert c.tips==1&&c.autoCalls==0 : "a player who touched the launcher stays there";
        System.out.println("PASS HyperOS tip: from the icon, before the automatic start, after initialization and file access, never during work or without focus; Open/Close buttons and a Don't-show-again check box");
    }
}
'''
    work = folder / "hyperos-tip"
    work.mkdir()
    path = work / "HyperOsTipCheck.java"
    path.write_text(program, encoding="utf-8")
    subprocess.run([tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(work), str(path)], check=True)
    subprocess.run([tool("java"), "-ea", "-cp", str(work), "HyperOsTipCheck"], check=True)


def check(root, folder):
    spec_checks(root, folder)
    game_turbo_checks(root, folder)
    tip_checks(root, folder)
    print("PASS game-mode tip, port.json and manifest: gameModeNotice is a boolean and on by default, the vendors' game tools are queried only with it")
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-hyperos-") as temporary:
        check(Path(__file__).resolve().parents[1], Path(temporary))
