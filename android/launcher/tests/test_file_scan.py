"""Exercise production file-scan callbacks with deliberately delayed worker results."""
from pathlib import Path
import re
import subprocess
import tempfile
from test_group_ui import method


def check(root, folder):
    from run_tests import java_tool
    source = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    extracted = method(source, "private static final class FileStatus")
    extracted += "\n" + method(source, "private void rescanFiles(")
    extracted += "\n" + re.search(r"    private boolean ready\([^\n]+", source).group()
    program = r'''
import java.util.*;
import java.util.concurrent.Callable;
import java.util.function.Consumer;
class Spec { static class Distribution {} static class Part {} }
class Texts { static final int PLAY=1,GAME_FILES=2;static String failure(Object c,Object e){return "failed";} }
class Failure { static Object of(Object e){return e;} }
class FileScanCheck {
    /* PRODUCTION */
    FileStatus installed=new FileStatus();
    Spec.Distribution selected=new Spec.Distribution();
    boolean initializing,scanningFiles,scanAgain,autoLaunchPending,playRequestedPending,focus=true;
    final int[] ALL_SECTIONS={1,2,3};int[] refreshed;
    int renders,launches,errors;
    final List<Runnable> workers=new ArrayList<>();boolean fail;
    FileStatus disk=new FileStatus();
    void inspectFiles(FileStatus next){
        if(fail)throw new IllegalStateException("unreadable");
        next.ready.addAll(disk.ready);next.missing.putAll(disk.missing);next.conflict=disk.conflict;
    }
    <T>void background(Callable<T> work,Consumer<T> done,Consumer<Throwable> error){
        workers.add(()->{T result;try{result=work.call();}catch(Exception e){error.accept(e);return;}done.accept(result);});
    }
    void complete(){workers.remove(0).run();}
    boolean hasWindowFocus(){return focus;}
    void checkRenderer(){++renders;}
    boolean launchWhenReady(){assert !scanningFiles&&!initializing;++launches;return false;}
    void refresh(int... sections){refreshed=sections;}
    void note(int section,String text,boolean error){assert error;++errors;}
    public static void main(String[] args){
        FileScanCheck c=new FileScanCheck();c.initializing=true;c.rescanFiles();
        assert c.workers.isEmpty();c.initializing=false;
        c.rescanFiles();assert c.scanningFiles&&c.refreshed==null;
        c.complete();assert !c.scanningFiles&&Arrays.equals(c.refreshed,new int[]{Texts.PLAY});

        c.rescanFiles();c.rescanFiles();c.rescanFiles();
        assert c.workers.size()==1 : "coalesce repeated refreshes";
        c.disk.ready.add(c.selected);c.complete();
        assert !c.ready(c.selected)&&c.scanningFiles&&c.workers.size()==1;
        assert c.renders==0 : "discard a result invalidated by a newer source";
        c.disk.ready.clear();c.complete();assert !c.ready(c.selected)&&!c.scanningFiles;

        c.rescanFiles();c.disk.ready.add(c.selected);c.complete();
        assert c.ready(c.selected)&&c.renders==1&&c.refreshed==c.ALL_SECTIONS;
        c.rescanFiles();c.disk.ready.clear();c.complete();
        assert !c.ready(c.selected)&&c.refreshed==c.ALL_SECTIONS : "removed files hide settings";

        c.installed.ready.add(c.selected);c.autoLaunchPending=c.playRequestedPending=true;
        c.fail=true;c.rescanFiles();c.complete();
        assert !c.ready(c.selected)&&!c.autoLaunchPending&&!c.playRequestedPending&&c.errors==1;

        c.fail=false;c.rescanFiles();c.initializing=true;
        FileStatus migrated=new FileStatus();c.installed=migrated;c.complete();
        assert c.installed==migrated&&!c.scanningFiles : "migration owns its newer snapshot";
        System.out.println("file scan: delayed results, removal, coalescing and migration passed");
    }
}
'''.replace("/* PRODUCTION */", extracted)
    path = folder / "FileScanCheck.java"
    path.write_text(program, encoding="utf-8")
    subprocess.run([java_tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(folder), str(path)], check=True)
    subprocess.run([java_tool("java"), "-ea", "-cp", str(folder), "FileScanCheck"], check=True)
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        check(Path(__file__).resolve().parents[1], Path(folder))
