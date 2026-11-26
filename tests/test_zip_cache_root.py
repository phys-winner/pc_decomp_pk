"""The real launcher cache selector must keep a mounted ZIP's cache after its sidecar appears."""
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[1]
    source = (root / "android/launcher/android/src/port/launcher/Install.java").read_text(encoding="utf-8")
    start = source.index("    static File textureCacheRoot(")
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    method = source[start:end]
    with tempfile.TemporaryDirectory(prefix="pk-zip-cache-root-") as temporary:
        work = Path(temporary)
        environment = work / "android/os/Environment.java"
        environment.parent.mkdir(parents=True)
        environment.write_text("""package android.os;
public class Environment {
    public static boolean isExternalStorageRemovable(java.io.File file) { return false; }
}
""", encoding="utf-8")
        check = work / "ZipCacheRootCheck.java"
        check.write_text("""import java.io.*; import java.util.*;
class Context {
    final File root; Context(File root) { this.root=root; }
    File getFilesDir() { return root; }
}
class Spec {
    boolean separateTextureCache=true;
    static class Distribution {
        String id="painkiller"; List<Object> parts=Arrays.asList(new Object());
    }
}
class Install {
    static String mounted="/storage/emulated/0/Download/game.zip";
    static String mount(Context c, Spec.Distribution d, Object p) { return mounted; }
""" + method + """
}
public class ZipCacheRootCheck {
    public static void main(String[] args) throws Exception {
        File root=new File(args[0]), game=new File(root,"sidecar");
        Context context=new Context(root); Spec spec=new Spec();
        Spec.Distribution distribution=new Spec.Distribution();
        File before=Install.textureCacheRoot(context,spec,distribution,game);
        if (!game.mkdir()) throw new AssertionError("sidecar creation");
        File after=Install.textureCacheRoot(context,spec,distribution,game);
        if (!before.equals(after) || before.equals(game)) throw new AssertionError("ZIP cache moved at first launch");
        Install.mounted="";
        if (!Install.textureCacheRoot(context,spec,distribution,game).equals(game))
            throw new AssertionError("writable folder cache changed");
        spec.separateTextureCache=false;
        if (!Install.textureCacheRoot(context,spec,distribution,game).equals(game))
            throw new AssertionError("non-separate cache changed");
        System.out.println("PASS: ZIP cache stays stable when its sidecar appears; folder cache stays in place");
    }
}
""", encoding="utf-8")
        subprocess.run([shutil.which("javac"), "-d", str(work), str(environment), str(check)], check=True)
        subprocess.run([shutil.which("java"), "-cp", str(work), "ZipCacheRootCheck", str(work)], check=True)


if __name__ == "__main__":
    main()
