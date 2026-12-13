"""Exercise real FixPack preparation across reordered choices and APK updates."""
from pathlib import Path
import subprocess
import tempfile

from test_upgrade_migration import toolchain

ROOT = Path(__file__).resolve().parents[1]


def test_completed_choices_survive():
    sources = {
        "android/content/Context.java": '''package android.content;
public class Context {
    public java.io.File dir;
    public android.content.res.AssetManager assets = new android.content.res.AssetManager();
    public android.content.pm.PackageManager pm = new android.content.pm.PackageManager();
    public java.io.File getFilesDir() { return dir; }
    public android.content.res.AssetManager getAssets() { return assets; }
    public android.content.pm.PackageManager getPackageManager() { return pm; }
    public String getPackageName() { return "test"; }
}''',
        "android/content/pm/PackageManager.java": '''package android.content.pm;
public class PackageManager {
    public static class NameNotFoundException extends Exception {}
    public PackageInfo info = new PackageInfo();
    public PackageInfo getPackageInfo(String n, int f) throws NameNotFoundException { return info; }
}''',
        "android/content/pm/PackageInfo.java": '''package android.content.pm;
public class PackageInfo { public long lastUpdateTime = 100; }''',
        "android/content/res/AssetManager.java": '''package android.content.res;
public class AssetManager {
    public int opens;
    public String[] list(String p) throws java.io.IOException {
        if (p.endsWith("fixes") || p.endsWith("gameplay")) return new String[]{"file"};
        return new String[0];
    }
    public java.io.InputStream open(String p) throws java.io.IOException {
        ++opens; return new java.io.ByteArrayInputStream(p.getBytes("UTF-8"));
    }
}''',
        "org/painkiller/port/FixPackTest.java": '''package org.painkiller.port;
import java.io.*;
import java.nio.file.*;
public class FixPackTest {
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] args) throws Exception {
        android.content.Context c = new android.content.Context(); c.dir = new File(args[0]);
        File a = FixPack.prepare(c,true,false);
        File b = FixPack.prepare(c,true,true);
        check(new File(a,".done").isFile() && new File(b,".done").isFile());
        int opens = c.assets.opens;
        check(a.equals(FixPack.prepare(c,true,false)) && c.assets.opens == opens);
        File partial = new File(a.getParentFile(),"gameplay-100"); partial.mkdirs();
        File stale = new File(partial,"stale"); Files.write(stale.toPath(),new byte[]{1});
        File ready = FixPack.prepare(c,false,true);
        check(!stale.exists() && new File(ready,".done").isFile());
        check(new File(a,".done").isFile() && new File(b,".done").isFile());
        c.pm.info.lastUpdateTime = 200;
        FixPack.prepare(c,true,false);
        check(!a.exists() && !b.exists() && !partial.exists());
        System.out.println("PASS completed choices retained, partial choice rebuilt, old build pruned");
    }
}''',
    }
    with tempfile.TemporaryDirectory(prefix="pk-fixpack-") as temp:
        folder = Path(temp)
        files = []
        for name, body in sources.items():
            path = folder / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(body, encoding="utf-8")
            files.append(str(path))
        subprocess.run([toolchain("javac"), "--release", "8", "-d", temp, *files,
                        str(ROOT / "android/app/src/org/painkiller/port/FixPack.java")], check=True)
        subprocess.run([toolchain("java"), "-cp", temp, "org.painkiller.port.FixPackTest",
                        str(folder / "files")], check=True)
