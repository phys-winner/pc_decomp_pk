"""Execute the production cold-launch and source-window lifecycle without Android timers."""
import os
from pathlib import Path
import re
import subprocess
import tempfile


def method(source, declaration):
    match = re.search(r"^    " + re.escape(declaration) + r"[^\n]*\{.*?^    }", source, re.M | re.S)
    assert match, declaration
    return match.group()


def check(root, folder):
    source = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    methods = "\n".join(method(source, name) for name in (
        "private boolean autoLaunch(", "private void play(", "private boolean startEdition(", "private void playRequested(", "private boolean launchWhenReady(",
        "@Override protected void onPause(", "@Override protected void onResume(", "@Override protected void onStop(",
        "@Override public void onUserInteraction("))
    gates = "\n".join(re.search(r"^    private boolean " + name + r"\(\).*", source, re.M).group()
                      for name in ("idle", "playReady"))
    program = r'''
import java.util.*;
class Intent {boolean getBooleanExtra(String key,boolean fallback){return fallback;}}
class ActivityNotFoundException extends RuntimeException {}
class Spec {boolean autoLaunch=true,allFilesAccess=true,localNetwork;static class Distribution {String id="game";}static class Option{}}
class Work {static Object current;static boolean busy(){return current!=null;}static boolean blocksPlay(){return false;}}
class Ui {boolean wide(){return false;}}
class Storage {static String LOCAL_NETWORK="lan";static boolean allFiles(Object c){return true;}static void requestAllFiles(Object c,int id){throw new AssertionError();}}
class Texts {static final int PLAY=1,R_CHECKING=2,GAME_FILES=3,RENDERER=4,OPTIONS=5,TEXTURES=6,SPACE=7,NOT_IN_BUILD=8;static String t(Object c,int id){return "notice";}}
class State {
    static final String CHOICES="choices";
    static String get(Object c,String file,String key,String fallback){return fallback;}
    static boolean put(Object c,String file,String key,String value){return true;}
    static String launch(String id){return id;}
    static Properties read(Object c,String file){Properties p=new Properties();p.setProperty("reached","1");p.setProperty("build","current");return p;}
}
class Launch {static String lastExit(Object c,Spec.Distribution d){return null;}
    static boolean reachedFrame(Object c,Spec.Distribution d,Properties p){return "1".equals(p.getProperty("reached"));}
    static boolean running,fail;
    static boolean running(Object c,Spec.Distribution d){return running;}
    static boolean present(Object c,Spec.Distribution d){return true;}
    static boolean migrationPending(){return false;}
    static String build(Object c){return "current";}
    static void resume(HandoffCheck c,Spec.Distribution d){c.events.add("resume");}
    static void start(HandoffCheck c,Spec.Distribution d,String renderer,Object hooks){
        if(fail)throw new ActivityNotFoundException();
        assert !c.finished&&!c.finishAfterLaunch;c.events.add("start");
    }
}
class Probe {static boolean running(Object c){return false;}}
class Handler {
    int delayed;
    void postDelayed(Runnable r,long delay){delayed++;}
    void removeCallbacks(Runnable r){}void post(Runnable r){throw new AssertionError();}
}
class Activity {
    final List<String> events=new ArrayList<>();boolean finished;
    protected void onPause(){events.add("super.pause");}
    protected void onResume(){events.add("super.resume");}
    protected void onStop(){events.add("super.stop");}
    public void onUserInteraction(){}
    void finish(){finished=true;events.add("finish");}
    boolean isFinishing(){return finished;}
    boolean isDestroyed(){return false;}
}
public class HandoffCheck extends Activity {
    static final String EXTRA_SHOW="show";static final int ASK_PERMISSION=1,PROBE_POLL_MS=100;
    boolean initializing,scanningFiles,autoLaunchPending,playRequestedPending,finishAfterLaunch,touching,visible=true,gameReady=true,gpuNeeded;
    final Set<Integer> refreshPending=new LinkedHashSet<>();
    Spec spec=new Spec();Spec.Distribution selected=new Spec.Distribution();
    Object hooks,gpu,textureScan,busy;Ui ui=new Ui();boolean layoutWide;Handler handler=new Handler();Runnable watcher=()->{};
    Intent getIntent(){return new Intent();}
    String installationConflict(){return null;}boolean ready(Spec.Distribution d){return gameReady;}
    boolean needsAllFiles(){return false;}boolean needsGpu(Spec.Distribution d){return gpuNeeded;}
    Spec.Distribution texturePlay;
    String effectiveRenderer(Spec.Distribution d){return "gles";}
    String rendererProblem(Spec.Distribution d,String id){return null;}
    void note(int section,String text,boolean error){}void refresh(int... sections){}
    boolean unasked(String permission,String key){return false;}void explainLan(Spec.Distribution d){throw new AssertionError();}
    Spec.Option offerDue(Spec.Distribution d){return null;}void offerOption(Spec.Distribution d,Spec.Option o){throw new AssertionError();}
    boolean offerTextures(Spec.Distribution d){return false;}
    static final String OFFER_ETC2_LAUNCH="offer.etc2.launch";
    boolean offerBeforeStart(Spec.Distribution d){return false;}
    boolean offerModTextures(Spec.Distribution d){return false;}
    boolean probeDecides(Spec.Distribution d){return false;}void setBusy(Object text){}void setBusy(int section,String text){}
    void initialize(boolean migration){throw new AssertionError();}void resumeFolderPicker(){}
    boolean hyperOsTip(){return false;}boolean rendererFailureOffer(){return false;}void build(){throw new AssertionError();}
''' + gates + "\n" + methods + r'''
    static void heldUntilHidden(HandoffCheck c){
        assert c.finishAfterLaunch&&!c.finished&&!c.idle();
        assert c.events.equals(Arrays.asList("start"));assert c.handler.delayed==0;
        c.onPause();assert !c.visible&&!c.finished : "pause is not evidence that the translucent underlay is hidden";
        c.onStop();assert c.finished;
        assert c.events.equals(Arrays.asList("start","super.pause","super.stop","finish"));
    }
    public static void main(String[] args){
        HandoffCheck auto=new HandoffCheck();assert auto.autoLaunch();heldUntilHidden(auto);
        HandoffCheck early=new HandoffCheck();early.initializing=true;
        Spec.Distribution chosen=new Spec.Distribution();early.play(chosen);
        assert early.selected==chosen&&early.playRequestedPending&&early.events.isEmpty();
        assert !early.launchWhenReady()&&early.events.isEmpty();
        early.initializing=false;assert early.launchWhenReady();heldUntilHidden(early);
        HandoffCheck rescanning=new HandoffCheck();rescanning.scanningFiles=true;rescanning.play(rescanning.selected);
        assert !rescanning.launchWhenReady()&&rescanning.events.isEmpty();
        rescanning.scanningFiles=false;rescanning.gameReady=false;
        assert !rescanning.launchWhenReady()&&rescanning.events.isEmpty() : "a stale Play cannot launch removed files";
        HandoffCheck missing=new HandoffCheck();missing.initializing=true;missing.gameReady=false;missing.play(missing.selected);
        missing.initializing=false;assert !missing.launchWhenReady()&&missing.events.isEmpty();
        HandoffCheck probing=new HandoffCheck();probing.initializing=true;probing.gpuNeeded=true;probing.play(probing.selected);
        probing.initializing=false;assert !probing.launchWhenReady()&&probing.events.isEmpty();
        probing.gpu=new Object();assert probing.launchWhenReady();heldUntilHidden(probing);
        HandoffCheck cancelled=new HandoffCheck();cancelled.initializing=true;cancelled.play(cancelled.selected);
        cancelled.onUserInteraction();cancelled.initializing=false;
        assert !cancelled.launchWhenReady()&&cancelled.events.isEmpty();
        HandoffCheck play=new HandoffCheck();play.play(play.selected);play.play(play.selected);heldUntilHidden(play);
        HandoffCheck background=new HandoffCheck();Work.current=new Object();
        assert !background.idle()&&background.playReady();background.play(background.selected);heldUntilHidden(background);
        Work.current=null;
        HandoffCheck requested=new HandoffCheck();requested.playRequestedPending=true;
        assert requested.launchWhenReady() : "a deferred source finish is still a successful handoff";
        heldUntilHidden(requested);
        HandoffCheck stopped=new HandoffCheck();stopped.onStop();assert !stopped.finished;
        Launch.fail=true;
        HandoffCheck failed=new HandoffCheck();assert !failed.autoLaunch();failed.play(failed.selected);
        failed.onStop();assert !failed.finishAfterLaunch&&!failed.finished&&failed.events.equals(Arrays.asList("super.stop"));
        Launch.fail=false;Launch.running=true;
        HandoffCheck running=new HandoffCheck();assert running.autoLaunch();
        assert running.finished&&!running.finishAfterLaunch&&running.events.equals(Arrays.asList("resume","finish"));
        Launch.running=false;
        HandoffCheck returned=new HandoffCheck();returned.play(returned.selected);returned.onPause();returned.onResume();
        assert !returned.finishAfterLaunch&&returned.idle()&&returned.visible&&!returned.finished;
        returned.onStop();assert !returned.finished : "an uncovered source remains usable if a translucent game returns without stopping it";
        System.out.println("PASS launch handoff: cold play/autostart/requested launch wait only for source onStop, no timer, no pause finish, failure and existing-game behavior, usable translucent return");
    }
}
'''
    with tempfile.TemporaryDirectory(prefix="launcher-handoff-", dir=folder) as temporary:
        work = Path(temporary)
        path = work / "HandoffCheck.java"
        path.write_text(program, encoding="utf-8")
        java = Path(os.environ["JAVA_HOME"]) / "bin"
        subprocess.run([str(java / "javac.exe"), "--release", "8", "-Xlint:-options", "-d", str(work), str(path)], check=True)
        subprocess.run([str(java / "java.exe"), "-ea", "-cp", str(work), "HandoffCheck"], check=True)
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-handoff-tests-") as temporary:
        check(Path(__file__).resolve().parents[1], Path(temporary))
