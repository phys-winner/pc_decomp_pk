"""Package libpainkiller.so, GameActivity and the shared port launcher into a signed APK.

The launcher base (android/launcher, a plain copy of ../launcher; PORT_LAUNCHER overrides it) is the
home-screen entry: its sources are rendered into org.painkiller.port.launcher, the manifest markers are
expanded from android/port.json, assets/launcher carries port.json and build.json, and libportprobe.so
(the Vulkan driver check behind the Vulkan renderer mode) goes beside libpainkiller.so.

The renderer's shaders are a file of the APK, not of the library: tools/build_shaders.py builds
build/shaders/pkr_shaderlib.bin from the game's Shaders.pak, and it goes to
assets/shaders/pkr_shaderlib.bin, where the renderer loads it at startup.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from dependencies import prepare_all

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
JDK = Path(os.environ.get("JAVA_HOME", r"C:\Portable\jdk-24.0.1"))
TOOLS = SDK / "build-tools" / "37.0.0"
ANDROID = SDK / "platforms" / "android-37.2" / "android.jar"
# The NDK tools/build_android.py pins: ANDROID_NDK_HOME may name r16, which lacks the aarch64 sysroot.
NDK = SDK / "ndk" / "27.2.12479018"
LIBRARY = ROOT / "build" / "android" / "libpainkiller.so"
SHADER_LIBRARY = ROOT / "build" / "shaders" / "pkr_shaderlib.bin"
SHADER_ASSET = "shaders/pkr_shaderlib.bin"
OUT = ROOT / "build" / "android" / "painkiller.apk"
KEYSTORE = ROOT / "build" / "android" / "debug.keystore"
# The launcher base: PORT_LAUNCHER, the shared sibling checkout, then the vendored copy.
LAUNCHER = next((path for path in (Path(os.environ["PORT_LAUNCHER"]) if os.environ.get("PORT_LAUNCHER") else None,
                                   ROOT.parent / "launcher", ROOT / "android/launcher")
                 if path is not None and (path / "tools/launcher.py").is_file()), None)
# License texts at the assets root; android/port.json (app.licenses) gives each its title. The launcher
# also lists every file of assets/licenses/ by its file name, so the titled ones stay out of it.
LICENSES = (
    (ROOT / "LICENSE", "painkiller-port-license.txt"),
    (ROOT / "THIRD_PARTY_NOTICES.md", "third-party-notices.txt"),
    (ROOT / "reference" / "minimp3" / "LICENSE", "minimp3-license.txt"),
    (ROOT / "licenses" / "dlmalloc.txt", "dlmalloc-license.txt"),
    (ROOT / "licenses" / "glslang.txt", "glslang-license.txt"),
    (ROOT / "reference" / "pcrecomp" / "LICENSE", "pcrecomp-license.txt"),
    (ROOT / "reference" / "fsr1" / "license.txt", "fsr1-license.txt"),
    (ROOT / "reference" / "mojoshader" / "LICENSE.txt", "mojoshader-license.txt"),
    (ROOT / "android" / "credits" / "fix-compilation-credits.txt", "fix-compilation-credits.txt"),
    (ROOT / "reference" / "astcenc" / "LICENSE.txt", "astcenc-license.txt"),
    (ROOT / "reference" / "etcpak" / "LICENSE.txt", "etcpak-license.txt"),
    (ROOT / "licenses" / "innoextract.txt", "innoextract-license.txt"),
    (ROOT / "licenses" / "boost.txt", "boost-license.txt"),
    (ROOT / "licenses" / "bzip2.txt", "bzip2-license.txt"),
    (ROOT / "licenses" / "liblzma.txt", "liblzma-license.txt"),
)
# The launcher's texture converter (tools/build_texconv.py; android/texconv).
TEXCONV = ROOT / "build" / "android" / "texconv" / "libpktex.so"
# The app-local Vulkan drivers of the modes "vulkan-turnip" and "vulkan-panvk" (android/render/pkr_vkdriver.c):
# adrenotools with its hooks and libc++_shared, Mesa Turnip, Mesa PanVK. Pinned by SHA-256 in
# config/vulkan-runtime.json. adrenotools, its hooks, libc++_shared and Turnip are a local input like the game
# files (original/vulkan-runtime; the same binaries The Sims 2, The Void, UT3 and BioShock pin). PanVK and its
# notice come from the one reference build all ports share, ../launcher/drivers/panvk (MANIFEST.json; override
# PORT_PANVK_REFERENCE), and must match both the manifest and the pin. Notices go to assets/licenses/.
VULKAN_RUNTIME = Path(os.environ.get("PK_VULKAN_RUNTIME", ROOT / "original" / "vulkan-runtime"))
VULKAN_PINS = ROOT / "config" / "vulkan-runtime.json"
PANVK_REFERENCE = Path(os.environ.get("PORT_PANVK_REFERENCE", ROOT.parent / "launcher" / "drivers" / "panvk"))
PANVK_LIBRARY, PANVK_NOTICE = "libvulkan_panfrost.so", "PanVK-JimVulkan-NOTICE.txt"
# PORT_GOG_READER: another copy of the same receipted reader (its build-receipt.json beside it).
GOG_READER = Path(os.environ.get("PORT_GOG_READER", ROOT.parent / "homm5" / "build" / "gog-android" / "libinnoextract.so"))
GOG_RECEIPT = GOG_READER.with_name("build-receipt.json")


def panvk_reference(notice):
    """The shared PanVK reference's library or notice, checked against its MANIFEST.json."""
    manifest = json.loads((PANVK_REFERENCE / "MANIFEST.json").read_text(encoding="utf-8"))
    entry = manifest["licence" if notice else "library"]
    path = PANVK_REFERENCE / entry["file"]
    if not path.is_file() or sha(path) != entry["sha256"]:
        raise SystemExit(f"{path}: missing or not the file MANIFEST.json names ({entry['sha256'][:12]}...)")
    return path


def vulkan_runtime():
    """[(file, packaged name)] of the driver libraries and of their notices, checked against the pins."""
    pins = json.loads(VULKAN_PINS.read_text(encoding="utf-8"))
    out = {"libraries": [], "licenses": []}
    for kind in out:
        for name, digest in pins[kind].items():
            if name in (PANVK_LIBRARY, PANVK_NOTICE):
                path = panvk_reference(name == PANVK_NOTICE)
            else:
                path = VULKAN_RUNTIME / ("licenses/" + name if kind == "licenses" else name)
            if not path.is_file() or sha(path) != digest:
                raise SystemExit(f"{path}: missing or not the pinned file ({digest[:12]}...)")
            out[kind].append((path, name))
    return out


FIX_COMPILATION = ROOT / "config" / "fix-compilation.json"
FIX_ASSETS = "fixes"


def run(*args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


def pack_fix_compilation(assets):
    """Randomguy7's Fix Compilation: the files config/fix-compilation.json lists, out of the pinned
    archive, as assets/fixes/<part>/Data/... (FixPack.java). Returns the parts and their file counts."""
    spec = json.loads(FIX_COMPILATION.read_text(encoding="utf-8"))
    archive = ROOT / spec["archive"]
    if not archive.is_file():
        raise SystemExit(f"missing {archive} (Randomguy7's Painkiller Fix Compilation v4.4 from ModDB)")
    if sha(archive) != spec["sha256"]:
        raise SystemExit(f"{archive}: SHA-256 differs from config/fix-compilation.json")
    sys.path.insert(0, str(ROOT / "tools"))
    import pkpak  # noqa: E402
    counts = {}
    with zipfile.ZipFile(archive) as z:
        for part, content in spec["parts"].items():
            target = assets / FIX_ASSETS / part
            count = 0
            for pak, extract in content["paks"].items():
                entries = pkpak.load_bytes(z.read(spec["root"] + pak))
                for name in extract["entries"]:
                    entry = entries.get(name.lower())
                    if entry is None:
                        raise SystemExit(f"{pak} has no {name}")
                    out = target / extract["to"] / name
                    out.parent.mkdir(parents=True, exist_ok=True)
                    out.write_bytes(entry[1])
                    count += 1
            for source, destination in content["files"].items():
                out = target / destination
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(z.read(spec["root"] + source))
                count += 1
            counts[part] = count
    return counts


def sha(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def gog_reader():
    """Use the locally built, receipted ARM64 Inno reader shared with Heroes V."""
    if not GOG_READER.is_file() or not GOG_RECEIPT.is_file():
        raise SystemExit(f"missing shared GOG reader {GOG_READER}; build it with ../homm5/tools/build_innoextract.py")
    receipt = json.loads(GOG_RECEIPT.read_text(encoding="utf-8"))
    binary = receipt.get("binary", {})
    if (receipt.get("abi") != "arm64-v8a" or receipt.get("min_sdk") != 26 or
            receipt.get("max_page_size") != 16384 or
            binary.get("file") != GOG_READER.name or binary.get("bytes") != GOG_READER.stat().st_size or
            binary.get("sha256") != sha(GOG_READER)):
        raise SystemExit(f"{GOG_RECEIPT}: shared GOG reader receipt does not match the ARM64 binary")
    return GOG_READER


def port_lua_asset():
    """Keep the port text UTF-8 until Lua selects a stock font encoding."""
    encodings = {"western": "iso-8859-1", "central": "cp1250", "russian": "cp1251"}
    lookup = {}
    for name, encoding in encodings.items():
        entries = ['["’"]="\\039"'] if name == "western" else []
        for byte in range(0xA0 if name == "western" else 0x80, 0x100):
            char = bytes([byte]).decode(encoding, errors="ignore")
            if char:
                # The stock Russian tables use 0xBE for "я"; 0xFF ends a drawn string.
                glyph = 0xBE if name == "russian" and byte == 0xFF else byte
                entries.append(f'["{char}"]="\\{glyph:03d}"')
        lookup[name] = "{" + ",".join(entries) + "}"
    tables = "\n".join(f"local {name} = {table}" for name, table in lookup.items())
    header = tables + ("\nlocal PortTextGlyphs = { russian = russian, czech = central, polish = central,"
                       " german = western, french = western, italian = western, spanish = western }\n")
    port_dir = ROOT / "android" / "port"
    port = (port_dir / "Port.lua").read_text(encoding="utf-8")
    gameplay = (port_dir / "Gameplay.lua").read_text(encoding="utf-8")
    return (header + port + "\n" + gameplay).encode("utf-8")


def main():
    prepare_all()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--compress-library", action="store_true",
                        help="deflate libpainkiller.so in the APK (about 22 instead of 60 MB; Android extracts it "
                             "at install either way): for devices short of free space")
    args = parser.parse_args()
    for required in (TOOLS / "aapt2.exe", TOOLS / "zipalign.exe", TOOLS / "lib" / "d8.jar",
                     TOOLS / "lib" / "apksigner.jar", ANDROID, LIBRARY, JDK / "bin" / "javac.exe", NDK):
        if not required.exists():
            raise SystemExit(f"missing {required}")
    for source, _name in LICENSES:
        if not source.is_file():
            raise SystemExit(f"missing {source}")
    if LAUNCHER is None:
        raise SystemExit("the launcher base is missing: copy it to android/launcher or set PORT_LAUNCHER")
    sys.path.insert(0, str(LAUNCHER / "tools"))
    import launcher as port_launcher  # noqa: E402  (the base's tools/launcher.py)
    run(sys.executable, LAUNCHER / "tools" / "icons.py", "check", ROOT / "android/app/res")
    OUT.parent.mkdir(parents=True, exist_ok=True)
    if not KEYSTORE.is_file():
        run(JDK / "bin" / "keytool.exe", "-genkeypair", "-keystore", KEYSTORE,
            "-storepass", "android", "-keypass", "android", "-alias", "androiddebugkey",
            "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000",
            "-dname", "CN=Android Debug,O=Android,C=US")
    library_sha = sha(LIBRARY)
    run(sys.executable, ROOT / "tools/build_texconv.py")
    drivers = vulkan_runtime()
    gog = gog_reader() if json.loads((ROOT / "android/port.json").read_text(encoding="utf-8")).get("app", {}).get("gogInstaller") else None
    # The shader library (cached by its inputs; builds it when Shaders.pak or a shader source changed).
    run(sys.executable, ROOT / "tools/build_shaders.py")
    shader_sha = sha(SHADER_LIBRARY)
    with tempfile.TemporaryDirectory(prefix="pk-apk-") as temporary:
        stage = Path(temporary)
        classes, dex, assets = stage / "classes", stage / "dex", stage / "assets"
        for directory in (classes, dex, assets):
            directory.mkdir()
        # The launcher: its sources in this game's package, the manifest with its markers expanded,
        # assets/launcher (port.json, build.json).
        prepared = port_launcher.prepare(ROOT / "android/port.json", ROOT / "android/app/AndroidManifest.xml",
                                         stage / "launcher")
        shutil.copytree(Path(prepared["assets"]) / "launcher", assets / "launcher")
        for source, name in LICENSES:
            shutil.copy2(source, assets / name)
        (assets / "licenses").mkdir(parents=True, exist_ok=True)
        for source, name in drivers["licenses"]:
            shutil.copy2(source, assets / "licenses" / name)
        (assets / SHADER_ASSET).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(SHADER_LIBRARY, assets / SHADER_ASSET)
        # The port's page in the game's options (android/host/pk_port.c writes it into the overlay).
        (assets / "port").mkdir(parents=True, exist_ok=True)
        (assets / "port/Port.lua").write_bytes(port_lua_asset())
        # GameActivity adds the resolved locale and installs this loader in the userdata overlay.
        shutil.copy2(ROOT / "android/port/Loader.lua", assets / "port/Loader.lua")
        from stock_scripts import asset_bytes
        (assets / "port/stock-scripts.txt").write_bytes(asset_bytes(
            json.loads((ROOT / "config/stock-scripts.json").read_text(encoding="utf-8"))))
        # Randomguy7's Fix Compilation: the port's copy of the files it uses (FixPack.java).
        fix_counts = pack_fix_compilation(assets)
        print(f"Fix Compilation: {fix_counts}", flush=True)
        # The launcher's Vulkan driver check (process :probe) behind the Vulkan renderer mode.
        probe = port_launcher.build_probe(stage / "probe", prepared["package"], ndk=NDK, api=26) if prepared["probe"] else None
        resources = stage / "resources.zip"
        run(TOOLS / "aapt2.exe", "compile", "--dir", ROOT / "android/app/res", "-o", resources)
        run(TOOLS / "aapt2.exe", "link", "-I", ANDROID, "--manifest", prepared["manifest"],
            "--min-sdk-version", "26", "--target-sdk-version", "37",
            "-A", assets, resources, "-o", stage / "base.apk")
        sources = sorted((ROOT / "android/app/src").rglob("*.java")) + [Path(p) for p in prepared["sources"]]
        javac_args = stage / "javac.args"
        javac_args.write_text("\n".join('"' + p.as_posix() + '"' for p in sources), encoding="utf-8")
        run(JDK / "bin" / "javac.exe", "--release", "8", "-encoding", "UTF-8",
            "-cp", ANDROID, "-d", classes, "@" + str(javac_args))
        # An argument file: the class list outgrows the Windows command line.
        d8_args = stage / "d8.args"
        d8_args.write_text("\n".join(str(p) for p in sorted(classes.rglob("*.class"))), encoding="utf-8")
        run(JDK / "bin" / "java.exe", "-cp", TOOLS / "lib" / "d8.jar", "com.android.tools.r8.D8",
            "--lib", ANDROID, "--min-api", "26", "--output", dex, "@" + str(d8_args))
        unsigned = stage / "unsigned.apk"
        shutil.copy2(stage / "base.apk", unsigned)
        with zipfile.ZipFile(unsigned, "a") as apk:
            apk.write(dex / "classes.dex", "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
            apk.write(LIBRARY, "lib/arm64-v8a/libpainkiller.so",
                      compress_type=zipfile.ZIP_DEFLATED if args.compress_library else zipfile.ZIP_STORED)
            if probe is not None:
                apk.write(probe, "lib/arm64-v8a/" + probe.name, compress_type=zipfile.ZIP_STORED)
            apk.write(TEXCONV, "lib/arm64-v8a/" + TEXCONV.name, compress_type=zipfile.ZIP_DEFLATED)
            if gog is not None:
                apk.write(gog, "lib/arm64-v8a/" + gog.name, compress_type=zipfile.ZIP_DEFLATED)
            for source, name in drivers["libraries"]:
                apk.write(source, "lib/arm64-v8a/" + name, compress_type=zipfile.ZIP_DEFLATED)
        probe_sha = sha(probe) if probe is not None else None
        aligned = stage / "aligned.apk"
        run(TOOLS / "zipalign.exe", "-f", "-P", "16", "4", unsigned, aligned)
        run(JDK / "bin" / "java.exe", "-jar", TOOLS / "lib" / "apksigner.jar", "sign",
            "--ks", KEYSTORE, "--ks-pass", "pass:android", "--key-pass", "pass:android",
            "--ks-key-alias", "androiddebugkey", "--out", OUT, aligned)
        run(JDK / "bin" / "java.exe", "-jar", TOOLS / "lib" / "apksigner.jar", "verify", OUT)
        run(TOOLS / "zipalign.exe", "-c", "-P", "16", "4", OUT)
        with zipfile.ZipFile(OUT) as apk:
            packed = apk.read("assets/" + SHADER_ASSET)
        if hashlib.sha256(packed).hexdigest() != shader_sha:
            raise SystemExit("the APK's shader library differs from " + SHADER_LIBRARY.relative_to(ROOT).as_posix())
    if sha(LIBRARY) != library_sha:
        raise SystemExit("libpainkiller.so changed while the APK was packaged; build it again")
    launcher_root = LAUNCHER.resolve()
    receipt = {
        "apk": OUT.relative_to(ROOT).as_posix(), "sha256": sha(OUT), "size": OUT.stat().st_size,
        "library_sha256": library_sha, "library_compressed": args.compress_library, "package": "org.painkiller.port",
        "shader_library": {"asset": "assets/" + SHADER_ASSET, "sha256": shader_sha, "size": SHADER_LIBRARY.stat().st_size},
        "launcher": {
            "base": launcher_root.relative_to(ROOT).as_posix() if ROOT in launcher_root.parents else launcher_root.name,
            "commit": port_launcher.git_commit(LAUNCHER), "package": prepared["package"],
            "build": prepared["build"], "spec_sha256": sha(ROOT / "android/port.json"), "probe_sha256": probe_sha,
        },
        "renderers": ["gles", "vulkan", "vulkan-turnip", "vulkan-panvk"],
        "texture_converter_sha256": sha(TEXCONV),
        "vulkan_drivers": {name: sha(path) for path, name in drivers["libraries"]},
    }
    OUT.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
