package org.painkiller.port;

import java.io.*;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;

/** Host harness for the verbatim Activity preparation block, refusal and loader writer.
 * Only Android/UI and script/config inspection dependencies are replaced at their boundaries. */
public final class ExecutableRetryTest {
    boolean fixesChecked,scriptsPreparing,modLoader,fixesFound,ended,started;
    int scriptsGeneration,configCalls,inspections,imageRefusals,warnings,nativeStarts;
    File fixesLayer,preparedExecutableImages;
    String fixesChoice="",uiLanguage="en",launchLanguage="en";
    AlertDialog executableDialog;
    Launch launch=new Launch();
    Intent intent=new Intent();
    final File root,game,mod,userdata;
    boolean configFailure;
    WeakReference<ExecutableRetryTest> current=new WeakReference<>(this);
    BlockingQueue<Runnable> ui=new LinkedBlockingQueue<>();
    ExecutableRetryTest(File root) throws IOException {
        this.root=root; game=new File(root,"game"); mod=new File(root,"mod"); userdata=new File(root,"mod_profile");
        Files.createDirectories(new File(game,"Bin").toPath()); Files.createDirectories(mod.toPath());
        for (String name:ExecutableCheck.NAMES)
            Files.copy(Paths.get("original/bin",name),new File(game,"Bin/"+name).toPath());
    }
    void startGame() {
        if (scriptsPreparing || executableDialog!=null || ended || started) return;
        File game=gameFolder(),mod=this.mod,userdata=this.userdata;
        String selectedMod=selectedModId(),mounted=null;
__PREPARATION__
        try { writeLanguageLoader(userdata,false); } catch (IOException e) { throw new RuntimeException(e); }
        nativeStarts++;
    }
__RESET__
__REFUSE__
__LOADER__
    File gameFolder() { return game; }
    File getCacheDir() { return new File(root,"cache"); }
    File getFilesDir() { return root; }
    String selectedModId() { return mod.getName(); }
    String userdataDir() { return userdata.getPath(); }
    Intent getIntent() { return intent; }
    boolean launcherFlag(String name,boolean fallback) { return fallback; }
    boolean isFinishing() { return false; }
    boolean isDestroyed() { return false; }
    String getPackageName() { return "test"; }
    android.content.pm.PackageManager getPackageManager() { return new android.content.pm.PackageManager(); }
    Assets getAssets() { return new Assets(); }
    void runOnUiThread(Runnable task) { ui.add(task); }
    String say(String... choices) { return choices[0]; }
    void showStatus(String reason) {}
    void toLauncher() {}
    void attempt() throws Exception {
        startGame();
        Runnable task=ui.poll(20,TimeUnit.SECONDS);
        check(task!=null,"retry must run the background preparation, not skip to nativeStart");
        task.run();
    }
    static void check(boolean value,String what) { if (!value) throw new AssertionError(what); }
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-executable-retry-");
        try {
            ExecutableRetryTest activity=new ExecutableRetryTest(root.toFile());
            String scenario=args[0];
            Path engine=new File(activity.game,"Bin/Engine.dll").toPath();
            byte[] original=Files.readAllBytes(engine),changed=original.clone();
            if (scenario.equals("config")) activity.configFailure=true;
            else if (scenario.equals("layout")) { changed[0x1000]^=1; Files.write(engine,changed); }
            else if (scenario.equals("prepare")) {
                changed[0x3e8fff]^=1; Files.write(engine,changed);
                Files.createDirectories(activity.getCacheDir().toPath());
                Files.write(new File(activity.getCacheDir(),"unchecked-images").toPath(),new byte[]{9});
            } else throw new AssertionError(scenario);
            activity.modLoader=true; activity.fixesLayer=root.toFile(); activity.fixesChoice="old";
            activity.preparedExecutableImages=root.toFile(); activity.fixesFound=true;
            activity.attempt();
            check(!activity.fixesChecked && !activity.scriptsPreparing && !activity.modLoader
                && activity.fixesLayer==null && activity.preparedExecutableImages==null
                && activity.fixesChoice.isEmpty() && !activity.fixesFound,"refusal must discard all preparation state");
            check(activity.nativeStarts==0 && activity.configCalls==1 && activity.inspections==1,"first refusal cannot run engine");
            // A resume/surface callback must not bypass an outstanding executable refusal dialog.
            if (activity.executableDialog!=null) {
                activity.startGame(); check(activity.configCalls==1 && activity.nativeStarts==0,"refusal remains modal");
                activity.executableDialog=null;
            }
            activity.configFailure=false; Files.write(engine,original);
            Path blocked=new File(activity.getCacheDir(),"unchecked-images").toPath();
            if (Files.isRegularFile(blocked)) Files.delete(blocked);
            activity.attempt();
            check(activity.configCalls==2 && activity.inspections==2 && activity.warnings==1 && activity.modLoader,
                "retry must repeat config, executable check and mod-loader choice, then show warning");
            Path loader=activity.userdata.toPath().resolve("overlay/Data/LScripts/Loader.lua");
            check(activity.nativeStarts==0 && !Files.exists(loader),"warning gates loader writing and engine start");
            activity.executableDialog.positive.run();
            check(activity.nativeStarts==1 && !Files.exists(loader),"OK starts without writing stock Loader.lua into mod profile");
            activity.refuse("injected later start refusal");
            activity.attempt();
            check(activity.configCalls==3 && activity.inspections==3 && activity.warnings==2,
                "a later retry repeats preparation and shows the warning again");
            System.out.println("PASS executable refusal/retry: "+scenario);
        } finally {
            try (java.util.stream.Stream<Path> paths=Files.walk(root)) {
                for (Path path:(Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
            }
        }
    }
    static class Intent {}
    static class Launch { void failed(String reason) {} }
    static class AlertDialog { Runnable positive; AlertDialog(Runnable positive) { this.positive=positive; } }
    static class Assets { InputStream open(String path) throws IOException { return new ByteArrayInputStream("stock loader".getBytes(StandardCharsets.US_ASCII)); } }
    static class Toast { static int LENGTH_LONG; static Toast makeText(Object context,String text,int duration) { return new Toast(); } void show() {} }
    static class ModConfig {
        static void prepare(File game,File mod,File userdata) throws IOException {
            ExecutableRetryTest a=owner; a.configCalls++; if (a.configFailure) throw new IOException("injected config failure");
        }
    }
    static ExecutableRetryTest owner;
    { owner=this; }
    static class ExecutableWarning {
        static ExecutableCheck.Result inspect(ExecutableRetryTest a,File game,File mod,String mount,String fd,String sidecar) {
            a.inspections++;
            Map<String,String> imported=Collections.singletonMap("Engine.dll",String.join("",Collections.nCopies(64,"1")));
            return ExecutableCheck.check(game,mod,"Test mod",imported,new ExecutableCheck.Cache(null),false);
        }
        static AlertDialog show(ExecutableRetryTest a,ExecutableCheck.Result result,String lang,Runnable accepted) {
            a.warnings++; return new AlertDialog(accepted);
        }
        static AlertDialog refusal(ExecutableRetryTest a,List<String> files,boolean layout,String lang,Runnable back) {
            a.imageRefusals++; return new AlertDialog(back);
        }
    }
    static class FixPack {
        static boolean present(Object a) { return true; }
        static String choice(boolean fixes,boolean gameplay) { return "fixes"; }
        static Set<String> paths(Object a,boolean fixes,boolean gameplay) throws IOException { return Collections.emptySet(); }
        static File prepare(Object a,boolean fixes,boolean gameplay) throws IOException { return owner.root; }
    }
    static class GameScripts {
        boolean modded=true,modLoader=true;
        List<String> changed=Collections.singletonList("Data/LScripts/Loader.lua");
        boolean conflicts(Set<String> paths) { return false; }
        static GameScripts inspectMounted(File index,File archive,File sidecar,File mod,InputStream manifest) throws IOException { return new GameScripts(); }
        static GameScripts inspectEffective(File game,File mod,InputStream manifest) throws IOException { return new GameScripts(); }
        static GameScripts inspectCached(File game,InputStream manifest,File cache,long build) throws IOException { return new GameScripts(); }
    }
    static class android {
        static class util { static class Log { static void i(String tag,String msg) {} static void w(String tag,String msg) {} } }
        static class system { static class Os { static String getenv(String key) { return null; } } }
        static class content { static class pm { static class PackageManager {
            static class NameNotFoundException extends Exception {}
            static class PackageInfo { long lastUpdateTime; }
            PackageInfo getPackageInfo(String name,int flags) throws NameNotFoundException { return new PackageInfo(); }
        } } }
    }
}
