"""Execute real launcher refresh callbacks across a JVM model of Android touch dispatch."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

from test_group_ui import method


def check(root, folder, candidate=None):
    source = (Path(candidate) if candidate else root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    methods = "\n".join(method(source, declaration) for declaration in (
        "@Override public boolean dispatchTouchEvent(", "@Override protected void onPause(",
        "private void refresh()", "private void refresh(int... sections)", "private void checkUpdates("))
    watch = re.search(r"    private final Runnable probeWatch =.*?^    };", source, re.M | re.S).group()
    assert "refresh(Texts.RENDERER, Texts.TEXTURES, Texts.PLAY);" in watch
    assert "refreshAbout();" not in method(source, "private void checkUpdates(")
    program = r'''
import java.util.*;
import java.util.concurrent.Callable;
class MotionEvent {
 static final int ACTION_DOWN=0,ACTION_UP=1,ACTION_MOVE=2,ACTION_CANCEL=3,ACTION_POINTER_DOWN=5,ACTION_POINTER_UP=6;
 final int action;MotionEvent(int action){this.action=action;}int getActionMasked(){return action;}
}
class View {static final int VISIBLE=0,GONE=8;Object getTag(){return null;}void requestFocus(){throw new AssertionError();}}
class LinearLayout {void removeAllViews(){}void setVisibility(int v){}View findFocus(){return null;}View findViewWithTag(Object tag){return null;}}
class Texts {
 static final int PERM_FILES=0,PLAY=1,GAME_FILES=2,RENDERER=3,OPTIONS=4,TEXTURES=5,SPACE=6,UPDATE_AVAILABLE=7,ABOUT=8;
 static final int UP_TO_DATE=9,UPDATE_FAILED=10;
 static String t(Object context,int key){return "notice";}static String fmt(Object context,int key,Object... args){return "error";}
}
class Spec {boolean updates=true;}
class Probe {static boolean checking;static boolean running(Object context){return checking;}}
class Updates {static Object check(Object context){return null;}static Object available(Object context){return null;}}
class Handler {
 int delayed;final ArrayDeque<Runnable> queue=new ArrayDeque<>();
 void postDelayed(Runnable callback,long delay){assert delay==400;delayed++;}
 void post(Runnable callback){queue.add(callback);}
 void run(){while(!queue.isEmpty())queue.poll().run();}
}
class Target {boolean attached=true;}
class Activity {
 boolean finishing,destroyed,dispatchResult=true,throwDispatch;int clicks,moves,cancelled;Runnable click;
 Target current=new Target(),pressed;final Handler handler=new Handler();
 public boolean dispatchTouchEvent(MotionEvent event){
  if(event.action==MotionEvent.ACTION_DOWN)pressed=current;
  if(event.action==MotionEvent.ACTION_MOVE){assert pressed!=null&&pressed.attached : "scroll target detached during MOVE";moves++;}
  if(event.action==MotionEvent.ACTION_UP){
   assert pressed==null||pressed.attached : "button detached before UP";
   if(pressed!=null){Target target=pressed;handler.post(()->{if(!target.attached){cancelled++;return;}clicks++;if(click!=null)click.run();});}
   pressed=null;
  }
  if(event.action==MotionEvent.ACTION_CANCEL)pressed=null;
  if(throwDispatch)throw new IllegalStateException("dispatch");return dispatchResult;
 }
 protected void onPause(){}boolean isFinishing(){return finishing;}boolean isDestroyed(){return destroyed;}
}
public class LauncherActivity extends Activity {
 Object ui=new Object();boolean checking,touching,finishAfterLaunch,visible=true;int touchSequence;
 final Set<Integer> refreshPending=new LinkedHashSet<>();
 Spec spec=new Spec();static final long PROBE_POLL_MS=400;
 final int[] rendered=new int[9];int total;Runnable pendingBackground;
 boolean initializing,gameSettingsVisible=true; Object selected;boolean ready(Object selection){return true;}
 final LinearLayout gameActions=new LinearLayout();
 final int[] ALL_SECTIONS={0,1,2,3,4,5,6,7,8};
 void rescanFiles(){}int failureOffers;boolean rendererFailureOffer(){++failureOffers;return false;}
 LinearLayout group(int section){return new LinearLayout();}boolean idle(){return true;}
 String installationConflict(){return null;}void note(String text,boolean error){}void note(int section,String text,boolean error){}
 void record(int section){rendered[section]++;total++;if(section==Texts.PLAY){current.attached=false;current=new Target();}}
 void refreshPermissions(){record(Texts.PERM_FILES);}void refreshDistributions(boolean idle){record(Texts.PLAY);}
 void refreshFiles(boolean idle){record(Texts.GAME_FILES);}void refreshRenderer(){record(Texts.RENDERER);}
 void refreshOptions(){record(Texts.OPTIONS);}void refreshTextures(boolean idle){record(Texts.TEXTURES);}
 void refreshSpace(boolean idle){record(Texts.SPACE);}void refreshUpdate(){record(Texts.UPDATE_AVAILABLE);}void refreshAbout(){record(Texts.ABOUT);}
 interface Done<T>{void accept(T value);}
 <T>void background(Callable<T> work,Done<T> done,Done<Throwable> failed){pendingBackground=()->{try{done.accept(work.call());}catch(Exception e){failed.accept(e);}};}
 /* METHODS */
 /* WATCH */
 boolean event(int action){return dispatchTouchEvent(new MotionEvent(action));}
 void drain(){handler.run();}
 public static void main(String[] args){
  Probe.checking=true;LauncherActivity probing=new LauncherActivity();
  probing.event(MotionEvent.ACTION_DOWN);
  for(int i=0;i<100;i++){probing.probeWatch.run();probing.event(MotionEvent.ACTION_MOVE);}
  assert probing.total==0&&probing.refreshPending.isEmpty()&&probing.handler.delayed==100;
  probing.event(MotionEvent.ACTION_UP);assert probing.clicks==0 : "views post their click";
  probing.drain();assert probing.clicks==1&&probing.cancelled==0&&probing.moves==100&&probing.total==0&&!probing.touching;
  Probe.checking=false;probing.probeWatch.run();assert probing.total==3;
  LauncherActivity tap=new LauncherActivity();tap.event(MotionEvent.ACTION_DOWN);Target original=tap.current;
  tap.refresh(Texts.PLAY);tap.probeWatch.run();tap.checkUpdates(false);tap.pendingBackground.run();
  assert original==tap.current&&original.attached&&tap.total==0&&tap.refreshPending.size()==5;
  assert tap.event(MotionEvent.ACTION_UP)&&tap.clicks==0&&tap.touching&&tap.refreshPending.size()==5&&tap.total==0
   : "no rebuild between UP and the click it posted";
  tap.drain();assert tap.clicks==1&&tap.cancelled==0 : "the Play click survives a pending refresh";
  assert !tap.touching&&tap.refreshPending.isEmpty();
  assert tap.total==5&&!original.attached : "refresh only requested sections once after the click";
  for(int section:new int[]{Texts.PLAY,Texts.RENDERER,Texts.TEXTURES,Texts.ABOUT,Texts.UPDATE_AVAILABLE})assert tap.rendered[section]==1;
  for(int section:new int[]{Texts.PERM_FILES,Texts.GAME_FILES,Texts.OPTIONS,Texts.SPACE})assert tap.rendered[section]==0;
  LauncherActivity scroll=new LauncherActivity();scroll.event(MotionEvent.ACTION_DOWN);
  scroll.probeWatch.run();scroll.event(MotionEvent.ACTION_MOVE);scroll.refresh(Texts.GAME_FILES);
  scroll.event(MotionEvent.ACTION_POINTER_DOWN);scroll.probeWatch.run();scroll.event(MotionEvent.ACTION_POINTER_UP);
  assert scroll.touching&&scroll.total==0;scroll.event(MotionEvent.ACTION_MOVE);
  scroll.event(MotionEvent.ACTION_CANCEL);assert scroll.total==0;scroll.drain();
  assert scroll.moves==2&&scroll.clicks==0&&scroll.total==4&&!scroll.touching;
  LauncherActivity ordinary=new LauncherActivity();ordinary.event(MotionEvent.ACTION_DOWN);ordinary.event(MotionEvent.ACTION_UP);
  ordinary.drain();assert ordinary.clicks==1&&ordinary.total==0&&!ordinary.touching;
  LauncherActivity clickRefresh=new LauncherActivity();clickRefresh.click=()->clickRefresh.refresh(Texts.OPTIONS);
  clickRefresh.event(MotionEvent.ACTION_DOWN);clickRefresh.event(MotionEvent.ACTION_UP);clickRefresh.drain();
  assert clickRefresh.clicks==1&&clickRefresh.total==1&&clickRefresh.rendered[Texts.OPTIONS]==1;
  LauncherActivity handoff=new LauncherActivity();handoff.click=()->{handoff.refresh(Texts.PLAY);handoff.finishAfterLaunch=true;handoff.finishing=true;};
  handoff.event(MotionEvent.ACTION_DOWN);handoff.event(MotionEvent.ACTION_UP);handoff.drain();
  assert handoff.clicks==1&&handoff.total==0&&handoff.refreshPending.isEmpty() : "launch keeps its source window intact";
  for(int stopped=0;stopped<2;stopped++){
   LauncherActivity closed=new LauncherActivity();closed.event(MotionEvent.ACTION_DOWN);closed.refresh(Texts.PLAY);
   closed.finishing=stopped==0;closed.destroyed=stopped==1;closed.event(MotionEvent.ACTION_CANCEL);closed.drain();
   assert closed.total==0&&closed.refreshPending.isEmpty();
  }
  LauncherActivity paused=new LauncherActivity();paused.event(MotionEvent.ACTION_DOWN);paused.refresh(Texts.PLAY);paused.onPause();
  assert !paused.touching&&paused.refreshPending.isEmpty();paused.refresh(Texts.PLAY);assert paused.total==1;
  LauncherActivity result=new LauncherActivity();result.dispatchResult=false;assert !result.event(MotionEvent.ACTION_DOWN);
  result.refresh(Texts.PLAY);assert !result.event(MotionEvent.ACTION_CANCEL)&&result.total==0;result.drain();assert result.total==1;
  LauncherActivity failed=new LauncherActivity();failed.event(MotionEvent.ACTION_DOWN);failed.refresh(Texts.PLAY);failed.throwDispatch=true;
  try{failed.event(MotionEvent.ACTION_CANCEL);throw new AssertionError();}catch(IllegalStateException expected){}
  failed.drain();assert !failed.touching&&failed.refreshPending.isEmpty()&&failed.total==1;
  LauncherActivity again=new LauncherActivity();again.event(MotionEvent.ACTION_DOWN);again.event(MotionEvent.ACTION_UP);
  again.event(MotionEvent.ACTION_DOWN);again.refresh(Texts.PLAY);again.drain();
  assert again.touching&&again.total==0&&again.clicks==1 : "the earlier touch's end does not end a newer one";
  again.event(MotionEvent.ACTION_UP);again.drain();assert !again.touching&&again.clicks==2&&again.cancelled==0&&again.total==1;
  System.out.println("PASS launcher touch refresh: input during 100 probe polls, one completion redraw, stable DOWN/UP target, scrolling and secondary pointers, selective async refresh after the posted click, cancel/pause cleanup, dispatch result/exception, launch/finish guards, newer touch kept");
 }
}
'''
    java = Path(os.environ["JAVA_HOME"]) / "bin"
    with tempfile.TemporaryDirectory(prefix="launcher-touch-refresh-", dir=folder) as temporary:
        work = Path(temporary)
        path = work / "LauncherActivity.java"
        path.write_text(program.replace("/* METHODS */", methods).replace("/* WATCH */", watch), encoding="utf-8")
        subprocess.run([str(java / "javac.exe"), "--release", "8", "-Xlint:-options", "-d", str(work), str(path)], check=True)
        result = subprocess.run([str(java / "java.exe"), "-ea", "-cp", str(work), "LauncherActivity"], capture_output=True, text=True)
        assert result.returncode == 0, result.stdout + result.stderr
        print(result.stdout, end="")
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-touch-refresh-tests-") as temporary:
        check(Path(__file__).resolve().parents[1], Path(temporary))
