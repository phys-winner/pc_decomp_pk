"""Run production grouped-folder migration and selection with real disk-backed State."""
import os
from pathlib import Path
import subprocess
import tempfile

def method(source, declaration):
    start = source.index("    " + declaration)
    body = source.index("{", start)
    depth = 1
    end = body + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]

def check(root, folder):
    with tempfile.TemporaryDirectory(prefix="shared-folders-", dir=folder) as temporary:
        work = Path(temporary)
        source = (root / "android/src/port/launcher/Install.java").read_text(encoding="utf-8")
        methods = "\n".join(method(source, declaration) for declaration in (
            "static String key(", "static List<File> legacyFolders(", "static boolean ambiguous(",
            "static File folder(", "static void choose(", "static File child(", "static List<String> missing(", "static String mount(",
            "static String relative(", "static boolean present(", "static boolean isLink(",
            "static void createUserFolders(", "static void ensureUserFolders("))
        activity = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
        initialize = method(activity, "private void initialize(")
        worker = initialize[initialize.index("background(() -> {"):initialize.index("}, interrupted -> {")]
        assert worker.index("Launch.migrate(this, hooks);") < worker.index("Install.ensureUserFolders(this, spec);")
        messages = "\n".join(method(activity, declaration) for declaration in (
            "private static final class FileStatus", "private void inspectFiles(",
            "private List<String> missing(", "private String missingSummary("))
        files = {
            "android/content/Context.java": """package android.content;import java.io.File;
public class Context {private final File files;public Context(File files){this.files=files;}public File getFilesDir(){return files;}}""",
            "port/launcher/State.java": (root / "android/src/port/launcher/State.java").read_text(encoding="utf-8"),
            "port/launcher/SharedFoldersCheck.java": """package port.launcher;
import java.io.*;import java.util.*;import android.content.Context;
class Work {static int warnings;static void warn(String text,Throwable error){warnings++;}}
class Storage {static boolean access=true;static boolean own(Context c,File path){return false;}static boolean allFiles(Context c){return access;}}
class Spec {
    static class Part {String id="game",folder,folderGroup="";Object title="game";boolean fixed;List<String> required=new ArrayList<>();Map<String,Object> userFolders=new LinkedHashMap<>();}
    static class Distribution {String id;List<Part> parts=new ArrayList<>();}
    List<Distribution> distributions=new ArrayList<>();File resolve(Context c,String path){return new File(path);}
}
class Install {
""" + methods + """
}
class Texts {
    static final int GROUP_PICK=1;
    static String t(Context c,int id){return "LEGACY_ROOT_CHOICE_REQUIRED";}
    static String of(Context c,Object value){return String.valueOf(value);}
}
class TestLauncher extends Context {
    Spec spec;TestLauncher(File files,Spec spec){super(files);this.spec=spec;}
    final FileStatus installed=new FileStatus();
    final Hooks hooks=new Hooks();
    static final class Hooks {
        String installationProblem(Context context,String edition,String part,File folder){return null;}
    }
    List<String> extraMissing(Spec.Distribution d,Spec.Part p){return new ArrayList<>();}
    String summary(Spec.Distribution d){inspectFiles(installed);return missingSummary(d);}
""" + messages + """
}
public class SharedFoldersCheck {
    static Spec.Distribution add(Spec spec,String id,String group,String folder){
        Spec.Distribution d=new Spec.Distribution();d.id=id;Spec.Part p=new Spec.Part();p.folderGroup=group;p.folder=folder;d.parts.add(p);spec.distributions.add(d);return d;
    }
    public static void main(String[] args)throws Exception{
        Context c=new Context(new File(args[0]));Spec spec=new Spec();
        Spec.Distribution vanilla=add(spec,"vanilla","gold","/default/gold"),hof=add(spec,"hof","gold","/default/gold"),toe=add(spec,"toe","","/default/toe");
        Spec.Part v=vanilla.parts.get(0),h=hof.parts.get(0),t=toe.parts.get(0);
        State.put(c,State.CHOICES,"part.vanilla.game","/old/base");State.put(c,State.CHOICES,"part.hof.game","/old/addon");
        State.put(c,State.CHOICES,"part.toe.game","/chosen/toe");State.put(c,State.CHOICES,"option.other","kept");
        assert Install.ambiguous(c,spec,vanilla,v)&&Install.ambiguous(c,spec,hof,h);
        assert Install.folder(c,spec,vanilla,v).equals(Install.folder(c,spec,hof,h));
        v.required.addAll(Arrays.asList("bin/game.exe","data/base.pak","data/patch.pak","DataLS/patch.pak"));
        String warning=new TestLauncher(new File(args[0]),spec).summary(vanilla);
        warning=warning.replace((char)92,'/');
        assert warning.startsWith("LEGACY_ROOT_CHOICE_REQUIRED")&&warning.contains("/old/base")&&warning.contains("/old/addon"):
            "the explicit legacy-root choice and old paths must survive the three-path summary limit: "+warning;
        assert State.get(c,State.CHOICES,"part.vanilla.game","").equals("/old/base");
        assert State.get(c,State.CHOICES,"part.hof.game","").equals("/old/addon");
        State.put(c,State.CHOICES,"part.vanilla.game","/old/gold");State.put(c,State.CHOICES,"part.hof.game","/old/./gold");
        assert !Install.ambiguous(c,spec,vanilla,v)&&Install.legacyFolders(c,spec,h).size()==1;
        assert Install.folder(c,spec,vanilla,v).equals(Install.folder(c,spec,hof,h));
        Install.choose(c,vanilla,v,new File("/chosen/gold"));
        Context reopened=new Context(new File(args[0]));
        assert Install.folder(reopened,spec,vanilla,v).equals(new File("/chosen/gold").getAbsoluteFile());
        assert Install.folder(reopened,spec,hof,h).equals(new File("/chosen/gold").getAbsoluteFile());
        assert !Install.ambiguous(reopened,spec,hof,h);
        assert Install.folder(reopened,spec,toe,t).equals(new File("/chosen/toe"));
        Install.choose(reopened,hof,h,new File("/chosen/other-gold"));
        assert Install.folder(c,spec,vanilla,v).equals(new File("/chosen/other-gold").getAbsoluteFile());
        assert Install.folder(c,spec,toe,t).equals(new File("/chosen/toe"));
        assert State.get(c,State.CHOICES,"option.other","").equals("kept");
        assert State.get(c,State.CHOICES,"part.vanilla.game","").equals("/old/gold");
        assert State.get(c,State.CHOICES,"part.hof.game","").equals("/old/./gold");
        File game=new File(args[0],"Gold"),tribes=new File(args[0],"Tribes");assert game.mkdirs()&&tribes.mkdirs();
        java.nio.file.Files.write(new File(game,"game.dat").toPath(),new byte[]{1});
        java.nio.file.Files.write(new File(tribes,"game.dat").toPath(),new byte[]{2});
        for(Spec.Part p:Arrays.asList(v,h,t)){p.required.clear();p.required.add("game.dat");p.userFolders.put("UserMODs","Mods");p.userFolders.put("Maps",null);}
        v.userFolders.put("UserCampaigns",null);t.userFolders.put("DuelPresets",null);
        File mods=new File(game,"usermods");assert mods.mkdir();
        java.nio.file.Files.write(new File(mods,"keep.h5u").toPath(),new byte[]{3,4,5});
        Install.choose(c,vanilla,v,game);Install.choose(c,toe,t,tribes);Install.ensureUserFolders(c,spec);
        assert new File(game,"Maps").isDirectory()&&new File(game,"UserCampaigns").isDirectory();
        assert new File(tribes,"UserMODs").isDirectory()&&new File(tribes,"DuelPresets").isDirectory();
        assert Arrays.equals(java.nio.file.Files.readAllBytes(new File(mods,"keep.h5u").toPath()),new byte[]{3,4,5});
        int modFolders=0;for(File f:game.listFiles())if(f.getName().equalsIgnoreCase("UserMODs"))modFolders++;assert modFolders==1;
        Install.ensureUserFolders(c,spec);assert Work.warnings==0 : "idempotent startup must preserve existing content";
        v.userFolders.put("PermissionPending",null);Storage.access=false;Install.ensureUserFolders(c,spec);
        assert !new File(game,"PermissionPending").exists();Storage.access=true;
        State.put(c,State.CHOICES,Install.key(vanilla,v)+".mount","content://archive");Install.ensureUserFolders(c,spec);
        assert !new File(game,"PermissionPending").exists();State.put(c,State.CHOICES,Install.key(vanilla,v)+".mount","");
        Install.ensureUserFolders(c,spec);assert new File(game,"PermissionPending").isDirectory();
        File uninstalled=new File(args[0],"NotInstalled");Install.choose(c,toe,t,uninstalled);Install.ensureUserFolders(c,spec);
        assert !uninstalled.exists() : "do not populate a default or incomplete game folder";
        v.userFolders.put("Ambiguous",null);v.folder=h.folder=game.getAbsolutePath();
        Context ambiguous=new Context(new File(args[0],"ambiguous-state"));
        State.put(ambiguous,State.CHOICES,"part.vanilla.game","/first/root");State.put(ambiguous,State.CHOICES,"part.hof.game","/second/root");
        Install.ensureUserFolders(ambiguous,spec);assert !new File(game,"Ambiguous").exists();
        int warned=Work.warnings;
        Install.createUserFolders(game,Arrays.asList("../escape","sub/../escape","/absolute","C:/escape","",".","UserMODs\\\\wrong"));
        assert Work.warnings==warned+7&&!new File(game.getParentFile(),"escape").exists();
        File occupied=new File(game,"Occupied");java.nio.file.Files.write(occupied.toPath(),new byte[]{6,7});
        Install.createUserFolders(game,Arrays.asList("Occupied","AfterOccupied"));
        assert Work.warnings==warned+8&&new File(game,"AfterOccupied").isDirectory();
        assert Arrays.equals(java.nio.file.Files.readAllBytes(occupied.toPath()),new byte[]{6,7});
        File outside=new File(args[0],"Outside"),link=new File(game,"Linked");assert outside.mkdir();
        boolean linked=false;
        try{java.nio.file.Files.createSymbolicLink(link.toPath(),outside.toPath());linked=true;}
        catch(IOException|UnsupportedOperationException failure){
            if(System.getProperty("os.name").startsWith("Windows"))
                linked=new ProcessBuilder("cmd","/c","mklink","/J",link.getAbsolutePath(),outside.getAbsolutePath()).redirectErrorStream(true).start().waitFor()==0;
        }
        assert linked : "the containment test needs an actual symbolic link or Windows junction";
        Install.createUserFolders(game,Arrays.asList("Linked/new"));
        assert Work.warnings==warned+9&&!new File(outside,"new").exists();
        assert link.delete()&&outside.isDirectory();
        System.out.println("PASS shared folders: two logical roots, legacy ambiguity, same-path migration, choice from either edition, real persisted reload, no file moves or old setting loss");
        System.out.println("PASS user folders: both roots, case preservation, idempotence, access/mount/ambiguity guards, missing game, occupied file and real link containment");
    }
}
""",
        }
        for name, data in files.items():
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(data, encoding="utf-8")
        java = Path(os.environ["JAVA_HOME"]) / "bin"
        subprocess.run([str(java / "javac.exe"), "--release", "8", "-d", str(work), *[str(work / path) for path in files]], check=True)
        subprocess.run([str(java / "java.exe"), "-ea", "-cp", str(work), "port.launcher.SharedFoldersCheck", str(work / "state")], check=True)
    return True

if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-shared-folders-") as temporary:
        check(Path(__file__).resolve().parents[1], Path(temporary))
