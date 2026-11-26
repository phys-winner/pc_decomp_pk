"""Run the shared launcher on connected Android devices, using a disposable APK without a game."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import launcher


def call(*args, timeout=120):
    return subprocess.check_output(list(map(str, args)), stderr=subprocess.STDOUT, timeout=timeout,
                                   encoding="utf-8", errors="replace")


def build(work, package, donor):
    sdk = Path(os.environ.get("ANDROID_HOME", Path(os.environ["LOCALAPPDATA"]) / "Android/Sdk"))
    bt = max((x for x in (sdk / "build-tools").iterdir() if (x / "d8.bat").is_file()),
             key=lambda x: tuple(int(n) for n in x.name.split(".") if n.isdigit()))
    android = max(sdk.glob("platforms/android-*/android.jar"), key=lambda x: int(x.parent.name[8:].split(".")[0]))
    java = Path(os.environ["JAVA_HOME"]) / "bin"
    manifest = work / "AndroidManifest.xml"
    manifest.write_text(f'''<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{package}">
<uses-sdk android:minSdkVersion="26" android:targetSdkVersion="35"/>
<!-- launcher:manifest -->
<application android:label="Launcher check" android:debuggable="true" android:extractNativeLibs="true">
<!-- launcher:application -->
</application><instrumentation android:name="port.launcher.DeviceLauncherCheck" android:targetPackage="{package}"/>
</manifest>''', encoding="utf-8")
    # "opengl": an earlier id, as a renamed mode keeps it; the renderer failure check reports the failure under it.
    modes = [dict(id="gles", kind="gles", title="OpenGL ES", gles="3.0", aliases=["opengl"]),
             dict(id="vulkan", kind="vulkan", title="Vulkan", vulkan="1.0", probe="version")]
    for kind, lib in (("turnip", "libut3_turnip.so"), ("panvk", "libvulkan_panfrost.so")):
        modes.append(dict(id=kind, kind=kind, title=kind, vulkan="1.1", probe="version", minSdk=30,
                          driver=lib, libraries=["libadrenotools.so", lib]))
    spec = dict(schema=1, app=dict(label="Launcher check", javaPackage="port.launcher", processes=dict(launcher=""),
                                    performanceHud=True, allFilesAccess=False, updates=False, hooks="port.launcher.DeviceLauncherCheck$Hooks"),
                distributions=[dict(id="check", activity="port.launcher.AbsentGameActivity", renderers=[m["id"] for m in modes],
                                    parts=[dict(id="game", folder="{private}/game", required=["sample.dat"])])],
                textures=dict(backend="port.launcher.DeviceLauncherCheck$Backend", formats=["DXT1","DXT3","DXT5","BC5","BC7_SRGB"]),
                renderers=dict(default="gles", modes=modes, failureWindowSeconds=45))
    port = work / "port.json"
    port.write_text(json.dumps(spec), encoding="utf-8")
    prepared = launcher.prepare(port, manifest, work / "prepared")
    classes, dex = work / "classes", work / "dex"
    classes.mkdir()
    dex.mkdir()
    call(java / "javac.exe", "--release", "8", "-encoding", "UTF-8", "-cp", android, "-d", classes,
         ROOT / "tests/DeviceLauncherCheck.java", *prepared["sources"])
    jar = work / "classes.jar"
    with zipfile.ZipFile(jar, "w") as z:
        for entry in classes.rglob("*.class"):
            z.write(entry, entry.relative_to(classes).as_posix())
    call(bt / "d8.bat", "--lib", android, "--min-api", "26", "--output", dex, jar)
    ndk = max(sdk.glob("ndk/[0-9]*"), key=lambda x: tuple(int(n) for n in x.name.split(".") if n.isdigit()))
    probe = launcher.build_probe(work / "probe", prepared["package"], ndk=ndk, api=26)
    unsigned, aligned, apk = (work / name for name in ("unsigned.apk", "aligned.apk", "signed.apk"))
    call(bt / "aapt2.exe", "link", "-I", android, "--manifest", prepared["manifest"], "-A", prepared["assets"], "-o", unsigned)
    libraries = {"libadrenotools.so", "libut3_turnip.so", "libvulkan_panfrost.so", "libmain_hook.so",
                 "libhook_impl.so", "libfile_redirect_hook.so", "libgsl_alloc_hook.so", "libc++_shared.so"}
    with zipfile.ZipFile(unsigned, "a") as out, zipfile.ZipFile(donor) as source:
        out.write(probe, "lib/arm64-v8a/libportprobe.so")
        out.write(dex / "classes.dex", "classes.dex")
        for name in source.namelist():
            if name.startswith("lib/arm64-v8a/") and Path(name).name in libraries:
                out.writestr(name, source.read(name))
    call(bt / "zipalign.exe", "-f", "-P", "16", "4", unsigned, aligned)
    key = work / "test.jks"
    call(java / "keytool.exe", "-genkeypair", "-alias", "check", "-keyalg", "RSA", "-dname", "CN=Launcher test",
         "-keystore", key, "-storepass", "android", "-keypass", "android", "-validity", "2")
    call(bt / "apksigner.bat", "sign", "--ks", key, "--ks-pass", "pass:android", "--out", apk, aligned)
    return apk


def screenshots(adb, command, package, folder, model):
    """Runs the instrumentation and takes a screenshot at each "SCREEN <package> <name>" mark it logs; the
    package name of this run tells its marks from older ones, so the device's log is not cleared."""
    folder.mkdir(parents=True, exist_ok=True)
    process = subprocess.Popen(list(map(str, command)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               encoding="utf-8", errors="replace")
    taken = set()
    name = "".join(ch if ch.isalnum() else "-" for ch in model)
    while process.poll() is None:
        log = call(*adb, "logcat", "-d", "-s", "LauncherCheck:I", timeout=60)
        for line in log.splitlines():
            marker = line.split("SCREEN " + package + " ", 1)
            if len(marker) == 2 and marker[1].strip() not in taken:
                point = marker[1].strip()
                taken.add(point)
                with open(folder / f"{name}-{point}.png", "wb") as out:
                    subprocess.run([*map(str, adb), "exec-out", "screencap", "-p"], stdout=out, check=True, timeout=60)
                print(f"{model}: screenshot {point}", flush=True)
        try:
            process.wait(timeout=0.7)
        except subprocess.TimeoutExpired:
            pass
    return process.stdout.read()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver-apk", type=Path, required=True, help="BioShock APK containing the two Mesa drivers and hooks")
    parser.add_argument("--device", action="append", help="ADB serial, repeatable. By default test every connected device.")
    parser.add_argument("--screens", type=Path, help="folder for screenshots at the check's marked points (renderer card, "
                        "Textures header, renderer failure dialog); the check then holds each point a few seconds")
    args = parser.parse_args()
    devices = args.device or [line.split()[0] for line in call("adb", "devices").splitlines() if line.endswith("\tdevice")]
    if not devices:
        parser.error("No connected devices")
    package = "org.port.launchercheck.t" + uuid.uuid4().hex[:12]
    with tempfile.TemporaryDirectory(prefix="port-launcher-check-") as temp:
        apk = build(Path(temp), package, args.driver_apk)

        def check(serial):
            adb = ["adb", "-s", serial]
            model = call(*adb, "shell", "getprop", "ro.product.model").strip()
            api = call(*adb, "shell", "getprop", "ro.build.version.sdk").strip()
            installed = False
            try:
                call(*adb, "install", "-t", apk)
                installed = True
                call(*adb, "shell", "input", "keyevent", "KEYCODE_WAKEUP")
                call(*adb, "shell", "wm", "dismiss-keyguard")
                command = [*adb, "shell", "am", "instrument", "-w"]
                if args.screens:
                    command += ["-e", "pauseMs", "5000"]
                command.append(package + "/port.launcher.DeviceLauncherCheck")
                if not args.screens:
                    result = call(*command, timeout=600)
                else:
                    result = screenshots(adb, command, package, args.screens, model)
                print(f"{model} API {api}\n{result}", flush=True)
                return "result=PASS" in result and "INSTRUMENTATION_CODE: -1" in result
            except (subprocess.SubprocessError, OSError) as error:
                print(f"{model}: {getattr(error, 'output', str(error))}", flush=True)
                return False
            finally:
                if installed:
                    call(*adb, "uninstall", package)

        with ThreadPoolExecutor(max_workers=len(devices)) as pool:
            results = list(pool.map(check, devices))
        return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
