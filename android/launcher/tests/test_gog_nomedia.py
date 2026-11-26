"""Execute production Gog.Job against a decoder that checks .nomedia before writing."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def method(source, signature):
    start = source.index("    " + signature)
    body = source.index("{", start)
    depth, end = 1, body + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


DECODER = r'''
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define MKDIR(p) _mkdir(p)
#define PAUSE() Sleep(100)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0700)
#define PAUSE() usleep(100000)
#endif
static void path(char *out, size_t size, const char *root, const char *name) {
    if (snprintf(out, size, "%s/%s", root, name) < 0 || strlen(out) >= size - 1) exit(90);
}
static void write_file(const char *name, const char *data) {
    FILE *out = fopen(name, "wb");
    if (!out || fwrite(data, 1, strlen(data), out) != strlen(data) || fclose(out)) exit(91);
}
int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--port-info")) {
        puts("GOG2\t1\t1\t3\t0\nFILE\t3\tdata/file.bin");
        return 0;
    }
    const char *root = NULL, *setup = argv[argc - 1];
    int include = 0, collision = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--output-dir")) root = argv[++i];
        else if (!strcmp(argv[i], "--include")) include = !strcmp(argv[++i], "/data/file.bin");
        else if (!strcmp(argv[i], "--collisions=error")) collision = 1;
    }
    if (!root || !include || !collision) return 92;
    char marker[4096], file[4096]; struct stat st;
    path(marker, sizeof(marker), root, ".nomedia");
    if (stat(marker, &st) || !(st.st_mode & S_IFREG) || st.st_size != 0) return 93;
    /* This signal is written only after observing the marker, before any output asset. */
    if (snprintf(file, sizeof(file), "%s.started", setup) < 0) return 94;
    write_file(file, "marker-before-extraction");
    path(file, sizeof(file), root, "data"); if (MKDIR(file)) return 95;
    path(file, sizeof(file), root, "data/file.bin"); write_file(file, "abc");
    puts(" - \"data/file.bin\""); fflush(stdout);
    const char *mode = strrchr(setup, '/');
    const char *back = strrchr(setup, '\\');
    if (!mode || (back && back > mode)) mode = back;
    mode = mode ? mode + 1 : setup;
    if (!strcmp(mode, "failure.exe")) return 9;
    if (!strcmp(mode, "cancel.exe")) for (;;) PAUSE();
    if (!strcmp(mode, "unknown.exe")) { path(file, sizeof(file), root, "unexpected.bin"); write_file(file, "x"); }
    if (!strcmp(mode, "nested.exe")) { path(file, sizeof(file), root, "data/.nomedia"); write_file(file, ""); }
    if (!strcmp(mode, "nonempty.exe")) write_file(marker, "x");
    if (!strcmp(mode, "missing.exe")) remove(marker);
    if (!strcmp(mode, "directory.exe")) { remove(marker); if (MKDIR(marker)) return 96; }
    return 0;
}
'''


HOST = r'''
package port.launcher;
import android.content.Context;
import java.io.*;import java.nio.file.*;import java.util.*;
class Spec {
    static class Part {String id="game",folderGroup="";boolean fixed;List<String> required=Arrays.asList("data/file.bin");List<Glob> needed=Arrays.asList(new Glob("data/"));}
    static class Distribution {String id="fixture";List<Part> parts=Arrays.asList(new Part());}
    String gogInstaller;List<Distribution> distributions=Arrays.asList(new Distribution());
    static Spec instance=new Spec();static Spec get(Context c){return instance;}
}
class Work {abstract static class Job {
    final File target;long total,done,itemsTotal,itemsDone;String file="";volatile boolean cancelled;
    Job(String title,File target){this.target=target;}abstract void work()throws Exception;
    void check()throws Failure {if(cancelled)throw new Failure(Failure.CANCELLED,null);}
}static void warn(String text,Throwable error){throw new AssertionError(text,error);}}
class State {static final String CHOICES="choices";static int choices;
    static void put(Context c,String name,String key,String value){if(!key.equals("importing"))choices++;}}
class Storage {static long free(File file){return file.getUsableSpace();}}
class Texts {static final int GOG_INSTALLING=1,GOG_BAD_INPUT=2,MISSING=3;
    static String t(Context c,int id){return "fixture "+id;}static String fmt(Context c,int id,String text){return text;}}
class PortHooks {static final PortHooks instance=new PortHooks();static int verified;
    static PortHooks of(Context c){return instance;}String installationProblem(Context c,String d,String p,File root){return null;}
    void verifyInstallation(Context c,String d,String p,File root){verified++;}}
public class GogNomediaCheck {
    static void require(boolean value,String why){if(!value)throw new AssertionError(why);}
    static final byte[] OLD={4,3,2,1};
    static void unchanged(File target)throws Exception {
        require(Arrays.equals(Files.readAllBytes(new File(target,"keep.bin").toPath()),OLD),"old target changed");
        require(Arrays.equals(Files.readAllBytes(new File(target,".nomedia").toPath()),OLD),"old marker changed");
        require(target.list().length==2,"old target gained files");
    }
    public static void main(String[] args)throws Exception {
        File owned=new File(args[0]);Context c=new Context(args[1]);Spec.instance.gogInstaller=args[2];
        Spec.Distribution d=Spec.instance.distributions.get(0);
        for(String mode:Arrays.asList("success","failure","cancel","unknown","nested","nonempty","missing","directory","reserved")) {
            File setup=new File(owned,mode+".exe");Files.write(setup.toPath(),new byte[]{'M','Z'});
            File target=new File(owned,mode),staged=new File(target+Install.PART),old=new File(target+Install.OLD);
            require(target.mkdir(),"create target");
            Files.write(new File(target,"keep.bin").toPath(),OLD);Files.write(new File(target,".nomedia").toPath(),OLD);
            if(mode.equals("reserved")){require(staged.mkdir(),"reserved stage");Files.write(new File(staged,".nomedia").toPath(),OLD);}
            Gog.Job job=new Gog.Job(c,Gog.inspect(c,setup),d,target);int previous=PortHooks.verified,choices=State.choices;
            Throwable[] error={null};Thread worker=new Thread(()->{try{job.work();}catch(Throwable e){error[0]=e;}},"gog-fixture");
            worker.start();
            if(mode.equals("cancel")) {
                long end=System.nanoTime()+10_000_000_000L;
                while(!new File(setup+".started").isFile()&&worker.isAlive()&&System.nanoTime()<end)Thread.sleep(10);
                require(new File(setup+".started").isFile(),"decoder never observed .nomedia");job.cancelled=true;
            }
            worker.join(15000);if(worker.isAlive()){job.cancelled=true;worker.join(2000);throw new AssertionError("decoder did not stop: "+mode);}
            require(!old.exists(),"old sibling leaked: "+mode);
            if(mode.equals("success")) {
                require(error[0]==null,"success failed: "+error[0]);
                File marker=new File(target,".nomedia");require(marker.isFile()&&marker.length()==0,"marker lost during commit");
                require(Arrays.equals(Files.readAllBytes(new File(target,"data/file.bin").toPath()),new byte[]{'a','b','c'}),"payload changed");
                require(target.list().length==2&&!new File(target,"keep.bin").exists(),"commit did not replace target");
                require(PortHooks.verified==previous+1&&State.choices==choices+1,"success skipped verification/choice");
                require(job.done==3&&job.total==3&&job.itemsDone==1&&job.itemsTotal==1,"marker counted as payload");
            } else {
                require(error[0]!=null,"accepted invalid output: "+mode);unchanged(target);
                require(PortHooks.verified==previous&&State.choices==choices,"invalid output verified/selected");
                if(mode.equals("cancel"))require(error[0] instanceof Failure&&((Failure)error[0]).code==Failure.CANCELLED,"wrong cancel error");
                if(Arrays.asList("unknown","nested","nonempty","missing","directory").contains(mode))
                    require(error[0] instanceof Failure&&((Failure)error[0]).code==Failure.CORRUPT,"wrong validation error: "+error[0]);
            }
            if(mode.equals("reserved")) {
                require(!new File(setup+".started").exists(),"decoder started with reserved stage");
                require(Arrays.equals(Files.readAllBytes(new File(staged,".nomedia").toPath()),OLD),"reserved stage overwritten");
            } else {
                require(!staged.exists(),"staging leaked: "+mode);
                require(new String(Files.readAllBytes(new File(setup+".started").toPath()),"UTF-8").equals("marker-before-extraction"),"decoder did not see marker before extraction");
            }
        }
        // Filesystem links must not become exceptions to strict output validation.
        File linkRoot=new File(owned,"link-check");require(linkRoot.mkdir(),"link root");
        File marker=new File(linkRoot,".nomedia");Files.createFile(marker.toPath());
        File outside=new File(owned,"outside.bin");Files.write(outside.toPath(),OLD);
        Gog.Job job=new Gog.Job(c,Gog.inspect(c,new File(owned,"success.exe")),d,new File(owned,"unused"));
        java.lang.reflect.Method validate=Gog.Job.class.getDeclaredMethod("validate",File.class,String.class);validate.setAccessible(true);
        try {
            Files.createSymbolicLink(new File(linkRoot,"unexpected-link").toPath(),outside.toPath());
            try {validate.invoke(job,linkRoot,"");throw new AssertionError("accepted output symlink");}
            catch(java.lang.reflect.InvocationTargetException e){require(e.getCause() instanceof Failure&&((Failure)e.getCause()).code==Failure.UNSAFE,"wrong link error");}
            Files.delete(new File(linkRoot,"unexpected-link").toPath());Files.delete(marker.toPath());Files.createSymbolicLink(marker.toPath(),outside.toPath());
            try {validate.invoke(job,linkRoot,"");throw new AssertionError("accepted marker symlink");}
            catch(java.lang.reflect.InvocationTargetException e){require(e.getCause() instanceof Failure,"wrong marker-link error");}
            System.out.println("PASS GOG symlink validation");
        }catch(FileSystemException|UnsupportedOperationException unavailable){System.out.println("SKIP GOG symlink creation: "+unavailable);}
        System.out.println("PASS GOG .nomedia before decoder, commit, strict validation, failure/cancel and reserved-stage preservation");
    }
}
'''


def check(root, folder):
    with tempfile.TemporaryDirectory(prefix="gog-nomedia-", dir=folder) as temporary:
        work = Path(temporary)
        compiler = ([shutil.which("zig"), "cc"] if shutil.which("zig") else
                    next(([shutil.which(name)] for name in ("cc", "gcc", "clang") if shutil.which(name)), None))
        if not compiler:
            raise RuntimeError("GOG .nomedia check needs a host C compiler (zig cc, cc, gcc or clang)")
        decoder = work / ("decoder.exe" if os.name == "nt" else "decoder")
        c_source = work / "decoder.c"
        c_source.write_text(DECODER, encoding="utf-8")
        subprocess.run([*compiler, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", str(c_source), "-o", str(decoder)], check=True)
        production = root / "android/src/port/launcher"
        install = (production / "Install.java").read_text(encoding="utf-8")
        actual_helpers = "\n".join(method(install, name) for name in (
            "static String relative(", "static boolean wanted(", "static File child(", "static List<String> missing(",
            "static void delete(", "static boolean isLink("))
        files = {
            "android/content/Context.java": '''package android.content;public class Context {
                public static class ApplicationInfo {public String nativeLibraryDir;}
                private final ApplicationInfo info=new ApplicationInfo();
                public Context(String path){info.nativeLibraryDir=path;}
                public Context getApplicationContext(){return this;}public ApplicationInfo getApplicationInfo(){return info;}}''',
            "port/launcher/Gog.java": (production / "Gog.java").read_text(encoding="utf-8"),
            "port/launcher/Glob.java": (production / "Glob.java").read_text(encoding="utf-8"),
            "port/launcher/Failure.java": (production / "Failure.java").read_text(encoding="utf-8"),
            "port/launcher/Install.java": '''package port.launcher;import java.io.*;import java.util.*;import android.content.Context;
                class Install {static final String PART=".part",OLD=".old";
                static void choose(Context c,Spec.Distribution d,Spec.Part p,File f){State.put(c,State.CHOICES,"chosen",f.getPath());}
                ''' + actual_helpers + "\n}",
            "port/launcher/GogNomediaCheck.java": HOST,
        }
        sources = []
        for name, content in files.items():
            path = work / "src" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
            sources.append(str(path))
        classes = work / "classes"
        subprocess.run([shutil.which("javac"), "--release", "8", "-encoding", "UTF-8", "-d", str(classes), *sources], check=True)
        owned = work / "owned"
        owned.mkdir()
        subprocess.run([shutil.which("java"), "-ea", "-cp", str(classes), "port.launcher.GogNomediaCheck",
                        str(owned), str(decoder.parent), decoder.name], check=True, timeout=60)
        return True
