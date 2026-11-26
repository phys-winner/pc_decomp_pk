"""Run the production grouping and DXT badge logic with a small JVM view model."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def method(source, declaration):
    match = re.search(r"^    " + re.escape(declaration) + r"[^\n]*\{.*?^    }", source, re.M | re.S)
    assert match, declaration
    return match.group()


def check(root, folder):
    source = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    ui = (root / "android/src/port/launcher/Ui.java").read_text(encoding="utf-8")
    assert "status.setTypeface(bold, Typeface.BOLD);" in method(ui, "View foldHeading(")
    texts = (root / "android/src/port/launcher/Texts.java").read_text(encoding="utf-8")
    assert "Нет поддержки: %s" in texts
    launch = (root / "android/src/port/launcher/Launch.java").read_text(encoding="utf-8")
    work = (root / "android/src/port/launcher/Work.java").read_text(encoding="utf-8")
    methods = "\n".join(method(source, name) for name in (
        "private TextView message(", "private static void attach(", "private LinearLayout section(",
        "private LinearLayout notice(", "private String textureState(", "private TextView recoveryButton(",
        "private void rescanTextures(", "private LinearLayout group(", "private void refresh(int... sections)",
        "private Spec.Mode textureMode(", "private List<String> originalFormats(", "private List<Renderers.Status> rendererStatuses(", "private void note(int section,", "private void note(String text,", "private boolean needsGpu(",
        "private String effectiveRenderer(", "private boolean launchWhenReady(", "@Override public void onUserInteraction(",
        "private void pickFolder(", "private void resumeFolderPicker(", "private void refreshDistributions(",
        "private void refreshFiles(", "private String missingSummary(", "private boolean allFixed("))
    methods += "\n" + re.search(r"    private boolean playReady\(\) [^\n]+", source).group()
    program = r'''
import java.util.*;
import java.io.File;
import java.util.concurrent.Callable;
class View {
    static final int VISIBLE=0,GONE=8,ACCESSIBILITY_LIVE_REGION_POLITE=1;
    int visibility; ViewGroup parent; Object tag; boolean focused,enabled=true;
    void setVisibility(int v){visibility=v;} int getVisibility(){return visibility;}
    Object getParent(){return parent;}
    Object getTag(){return tag;}void setTag(Object v){tag=v;}boolean requestFocus(){focused=true;return true;}
    interface Click {void run(View v);}void setOnClickListener(Click click){}
}
class ViewGroup extends View {
    final List<View> children=new ArrayList<>();
    void addView(View v){assert v.parent==null;children.add(v);v.parent=this;}
    void removeView(View v){assert children.remove(v);v.parent=null;}
    void removeAllViews(){for(View v:children)v.parent=null;children.clear();}
    View getChildAt(int n){return children.get(n);}int getChildCount(){return children.size();}
    void removeViewAt(int n){removeView(children.get(n));}
    View findFocus(){for(View v:children){if(v.focused)return v;if(v instanceof ViewGroup){View f=((ViewGroup)v).findFocus();if(f!=null)return f;}}return null;}
    View findViewWithTag(Object t){for(View v:children){if(t.equals(v.tag))return v;if(v instanceof ViewGroup){View f=((ViewGroup)v).findViewWithTag(t);if(f!=null)return f;}}return null;}
}
class LinearLayout extends ViewGroup {}
class TextView extends View {
    String text=""; int colour,effect; Object style; Runnable click;
    void setText(String v){text=v==null?"":v;} void setTextColor(int c){colour=c;}
    CharSequence getText(){return text;}int getCurrentTextColor(){return colour;}
    void setAccessibilityLiveRegion(int v){}
    void setTypeface(Object font){}
}
class Ui {
    static final int WARNING=3,PRIMARY=0,SECONDARY=1,QUIET=2; final int good=2,muted=4,accent=5,error=6;final Object bold=new Object();
    TextView button(String title,int kind,Runnable run){TextView t=label(title,15,text);t.click=run;t.tag=title;return t;}
    TextView button(String title,int kind,Object theme,Runnable run){TextView t=button(title,kind,run);t.style=theme;return t;}
    LinearLayout buttons(TextView... list){LinearLayout c=new LinearLayout();for(TextView v:list)c.addView(v);return c;}
    final int text=7;
    static void enable(View view,boolean enabled){view.enabled=enabled;}
    void attention(TextView view,boolean sparkle){view.effect=sparkle?2:1;}
    interface BoolSink{void set(boolean v);}
    static class Heading extends View {String summary;int colour;BoolSink click;}
    TextView label(String t,int sp,int c){TextView v=new TextView();v.setText(t);v.setTextColor(c);return v;}
    TextView heading(String t){return label(t,12,accent);}
    LinearLayout card(LinearLayout parent){LinearLayout c=new LinearLayout();parent.addView(c);return c;}
    View foldHeading(String title,String summary,int colour,boolean expanded,BoolSink changed){
        Heading h=new Heading();h.summary=summary;h.colour=colour;h.click=changed;return h;
    }
}
class Texts {
    static final int GAME_FILES=5,PLAY=0,RENDERER=59,SPACE=74,ABOUT=80,TEXTURES=98,
        SELECTED_RENDERER=71,TEX_SUPPORTED=222,TEX_MISSING=221,TEX_UNCHECKED=223,TEX_UNKNOWN_SOURCE=230,LAST_CRASH=231,PERM_FILES=40,UPDATE_AVAILABLE=90,OPTIONS=72,
        TEX_ORIGINALS=165,TEX_STATUS=166,TEX_CHECK_FAILED=167,COPY_DIAGNOSTICS=168,DIAGNOSTICS_COPIED=169,
        E_CLIPBOARD=170,RETRY_CHECK=171,OTHER_ARCHIVE=172,FOLDER=6,CHECKING=88,NOT_IN_BUILD=127,READY=2,
        NEEDS_FILES_ACCESS=133,MISSING=3,CHOOSE_GAME_FILES=185,REFUSED=134,LAST_EXIT=122,N_FAILED_DEFAULT=135,
        N_FAILED=70,RETURN=1,NOT_FOUND_YET=4,FIXED_HINT=10,IMPORT_FOLDER=8,IMPORT_ARCHIVE=9,ARCHIVE=7,
        GOG_IMPORT=175,GOG_HINT=176,PICKER_DISABLED_BUILTIN=130,PICKER_MISSING_BUILTIN=131,ENABLE=45,RF_NOTE=243,TEX_ALL_SUPPORTED=244;
    static String t(Object context,int id){return Integer.toString(id);}
    static String fmt(Object c,int id,Object... args){return t(c,id)+":"+Arrays.toString(args);}
    static String of(Object c,Object text){return text.toString();}
}
class Gpu {boolean probed=true;Long formats;}
class TextureBackend {static final int ASTC=2;static class Scan {List<String> formats;boolean originalsRemoved;int converted;String failure;}}
class State {static final String CHOICES="choices";static int writes;static final Properties values=new Properties();interface Change{void apply(Properties p);}static boolean update(Object c,String f,Change change){++writes;change.apply(values);return true;}}
class Pickers {
    static final int OK=0,FOLDER=1,ZIP=2,GOG=3,DISABLED=4;
    static int state(Object c){return OK;}static String disabledPackage(){return null;}static void openSettings(Object c,String name){}
}
class Uri {static String decode(String text){return text;}}
class android {static class os {static class Environment {
    static final String DIRECTORY_DOWNLOADS="Download";
    static File getExternalStoragePublicDirectory(String name){return new File(name);}
}}}
class Storage {
    static boolean access=true;static int requested;
    static boolean allFiles(Object c){return access;}
    static void requestAllFiles(Object c,int request){++requested;}
}
class Install {
    static String key(Spec.Distribution d,Spec.Part p){return (p.folderGroup.isEmpty()?d.id:p.folderGroup)+"."+p.id;}
    static File folder(Object c,Spec s,Spec.Distribution d,Spec.Part p){return new File("/games/"+(p.folderGroup.isEmpty()?d.id:p.folderGroup));}
    static String mount(Object c,Spec.Distribution d,Spec.Part p){return p.mount;}
    static File child(File root,String path){return null;}
}
class Launch {
    /* DXT SUPPORT */
    static boolean present(Object c,Spec.Distribution d){return d.present;}static boolean running(Object c,Spec.Distribution d){return d.running;}
    static String refusal(Object c,Spec.Distribution d){return null;}static String lastExit(Object c,Spec.Distribution d){return null;}
    static void resume(Object c,Spec.Distribution d){}
}
class Spec {
    List<String> formats(Distribution d){return textureFormats;} List<String> textureFormats=TextureFormats.DXT; String textureBackend="converter";
    static class Mode {String kind="gles",title="GLES"; int gles;String driverKey(){return kind.equals("turnip")||kind.equals("panvk")?kind:"stock";}boolean vulkanKind(){return !kind.equals("gles");}}
    static class Part {boolean fixed;String id="game",title="Data",folderTitle="Game",folderGroup="",mount="";Map<String,Object> userFolders=new LinkedHashMap<>();}
    static class Distribution {
        Object theme;
        String id="edition",title="Game",version="1.0";boolean present=true,ready=true,running;
        List<Part> parts=new ArrayList<>();List<String> renderers=new ArrayList<>(Arrays.asList("selected"));
    }
    final List<Distribution> distributions=new ArrayList<>();String gameFilesHint="Choose data",gogInstaller="";
    Distribution distribution(String id){for(Distribution d:distributions)if(d.id.equals(id))return d;return null;}
    final String defaultMode="selected";boolean updates=true,allFilesAccess=true;File storageRoot(){return new File(".");}
    final Mode selected=new Mode();Mode mode(String id){return id==null?null:selected;}
}
class Renderers {
    static class Status {} static int evaluations;
    static List<Status> evaluate(Object c,Spec s,Spec.Distribution d,Gpu gpu,boolean converted,boolean removed){++evaluations;return new ArrayList<>();}
    static String explicitChoice(Object c,Spec s,Spec.Distribution d,Object hooks){return null;}
    static String effective(String fallback,List<Status> statuses,String chosen,boolean explicit){return chosen;}
    static String failed(Object c,Spec.Distribution d){return null;}
}
class RendererFailure {String renderer="",reason="",kind="start";boolean inRules;static RendererFailure last(Object c,Spec s,Spec.Distribution d){return null;}}
class Activity {public void onUserInteraction(){}}
class Probe {static Map<String,String> result;static Map<String,String> report(Object c){return result;}}
class Work {
    static class Job {final int section;boolean finished,background;Job(int s){section=s;}boolean permitsPlay(){return background;}}
    static Job current;static boolean busy(){return current!=null&&!current.finished;}
    /* BLOCKS PLAY */
}
public class GroupUiCheck extends Activity {
    final Ui ui=new Ui(); final Spec spec=new Spec();Gpu gpu=new Gpu();
    Spec.Distribution selected=new Spec.Distribution(), texturePlay;Object hooks;
    String folderDistribution,promptedFiles;boolean folderPermissionPending;
    final Map<Integer,TextView> notes=new HashMap<>();
    final Map<Integer,LinearLayout> notices=new HashMap<>();
    TextureBackend.Scan textureScan;boolean textureScanning;String lastError="",textureSource="current";
    String textureSourceKey(){return "current";}
    static final int ASK_FOLDER=1,ASK_ZIP=2,ASK_PERMISSION=4,ASK_GOG=6;int picked,cleanupScans,updateChecks,copies;File pickedRoot;
    final LinearLayout work=new LinearLayout(),files=new LinearLayout(),textures=new LinearLayout(),space=new LinearLayout();
    final LinearLayout permissions=new LinearLayout(),distributions=new LinearLayout(),renderer=new LinearLayout(),options=new LinearLayout(),
        texturesBox=textures,update=new LinearLayout(),about=new LinearLayout();
    final List<Integer> rendered=new ArrayList<>();
    final LinearLayout gameActions=new LinearLayout();
    boolean gameSettingsVisible=true;
    static final int[] ALL_SECTIONS={Texts.PERM_FILES,Texts.PLAY,Texts.GAME_FILES,Texts.RENDERER,Texts.TEXTURES,Texts.OPTIONS,Texts.SPACE,Texts.UPDATE_AVAILABLE,Texts.ABOUT};
    String rendererTitle(Spec.Mode mode){return mode.title;}
    String busy;int busySection;boolean filesExpanded,texturesExpanded;int refreshes;
    boolean initializing,scanningFiles,autoLaunchPending,playRequestedPending,finishAfterLaunch,touching,finishing,autoResult;int autoCalls,requestedCalls;
    void checkRenderer(){}
    final Set<Integer> refreshPending=new LinkedHashSet<>();
    boolean autoLaunch(){++autoCalls;return autoResult;}void playRequested(){++requestedCalls;}boolean hyperOsTip(){return false;}boolean rendererFailureOffer(){return false;}
    boolean isFinishing(){return finishing;}boolean convertedTextures(){return false;}
    boolean idle(){return !initializing&&busy==null&&!Work.busy();}
    interface Done<T>{void accept(T v);}
    boolean deferBackground;final List<Runnable> pendingWrites=new ArrayList<>();
    <T>void background(Callable<T> work,Done<T> done,Done<Throwable> failed){
        Runnable task=()->{try{done.accept(work.call());}catch(Exception e){throw new AssertionError(e);}};
        if(deferBackground)pendingWrites.add(task);else task.run();
    }
    void pick(int kind,int request,File root){picked=kind;pickedRoot=root;}
    void scanCleanup(){++cleanupScans;}void checkUpdates(boolean manual){++updateChecks;}void copyDiagnostics(){++copies;}
    String installationConflict(){return null;}
    void record(int id){++refreshes;rendered.add(id);}
    void refreshPermissions(){record(Texts.PERM_FILES);}
    boolean needsAllFiles(){return true;}boolean ready(Spec.Distribution d){return d.ready;}
    List<String> missing(Spec.Distribution d,Spec.Part p){return new ArrayList<>(Arrays.asList("game.dat"));}
    void play(Spec.Distribution d){}
    void refreshRenderer(){record(Texts.RENDERER);}
    void refreshOptions(){record(Texts.OPTIONS);options.removeAllViews();TextView v=ui.label("Option",15,0);v.tag="option";options.addView(v);}
    void refreshTextures(boolean idle){record(Texts.TEXTURES);redraw(textures,Texts.TEXTURES);}
    void refreshSpace(boolean idle){record(Texts.SPACE);}void refreshUpdate(){record(Texts.UPDATE_AVAILABLE);}void refreshAbout(){record(Texts.ABOUT);}
    LinearLayout column(){return new LinearLayout();}
''' + methods + r'''
    LinearLayout redraw(LinearLayout holder,int id){holder.removeAllViews();return section(holder,id);}
    static Ui.Heading header(LinearLayout holder){return (Ui.Heading)((LinearLayout)holder.getChildAt(0)).getChildAt(0);}
    void badge(String kind,boolean gles,String bc,int expected,int colour){
        spec.selected.kind=kind;gpu.formats=gpu.probed ? (gles?84L:0L) : null;Probe.result=new HashMap<>();
        if(bc!=null){String d=spec.selected.driverKey();Probe.result.put(d+".status","ok");Probe.result.put(d+".formats",bc.equals("111")?"54":"44");}
        redraw(textures,Texts.TEXTURES);Ui.Heading h=header(textures);
        assert h.summary.contains("\n"+expected+(expected==Texts.TEX_ALL_SUPPORTED?"":":")) : h.summary;assert h.colour==colour;
        assert expected!=Texts.TEX_ALL_SUPPORTED||!h.summary.contains(Texts.TEX_SUPPORTED+":") : "one short line, not the list";
    }
    static TextView uiOption(GroupUiCheck c){TextView v=c.ui.label("Option",15,0);v.tag="option";v.focused=true;c.options.addView(v);return v;}
    static TextView button(ViewGroup holder,int id){return (TextView)holder.findViewWithTag(Integer.toString(id));}
    static int textCount(View view,String text){
        int count=view instanceof TextView&&((TextView)view).text.replace((char)92,'/').contains(text)?1:0;
        if(view instanceof ViewGroup)for(View child:((ViewGroup)view).children)count+=textCount(child,text);
        return count;
    }
    public static void main(String[] args){
        GroupUiCheck c=new GroupUiCheck();
        assert c.redraw(c.files,Texts.GAME_FILES).visibility==View.GONE;
        assert c.redraw(c.textures,Texts.TEXTURES).visibility==View.GONE;
        header(c.files).click.set(true);assert c.filesExpanded&&c.files.getChildCount()==1;
        assert c.redraw(c.files,Texts.GAME_FILES).visibility==View.VISIBLE;
        c.note(Texts.TEXTURES,"conversion failed",true);c.note(Texts.ABOUT,"up to date",false);
        c.redraw(c.textures,Texts.TEXTURES);
        assert c.message(Texts.TEXTURES).parent==c.notice(Texts.TEXTURES)&&c.notice(Texts.TEXTURES).parent==c.textures.getChildAt(0);
        assert c.message(Texts.TEXTURES).visibility==View.VISIBLE;
        assert c.message(Texts.TEXTURES).colour==c.ui.error;
        assert c.message(Texts.ABOUT).text.equals("up to date");
        assert c.notice(Texts.TEXTURES).getChildCount()==2;
        int writes=State.writes;c.note(Texts.TEXTURES,"conversion failed",true);
        assert State.writes==writes : "unchanged failures must not rewrite storage or rebuild actions";
        TextView retry=(TextView)((LinearLayout)c.notice(Texts.TEXTURES).getChildAt(1)).getChildAt(0);
        retry.click.run();assert c.rendered.contains(Texts.TEXTURES)&&c.message(Texts.TEXTURES).visibility==View.GONE;
        c.note(Texts.GAME_FILES,"bad archive",true);
        LinearLayout choices=(LinearLayout)c.notice(Texts.GAME_FILES).getChildAt(1);
        ((TextView)choices.getChildAt(0)).click.run();assert c.picked==Pickers.FOLDER;
        ((TextView)choices.getChildAt(1)).click.run();assert c.picked==Pickers.ZIP;
        c.textureScan=new TextureBackend.Scan();assert c.textureState().equals("165");
        c.textureScan.converted=2;assert c.textureState().contains("ASTC");
        c.textureScan.converted=1;assert c.textureState().contains("ETC2");
        c.textureScan.failure="bad";assert c.textureState().equals("167");
        c.textureScanning=true;assert c.textureState().equals("88");c.textureScanning=false;
        c.rendered.clear();View aboutCard=new View();c.about.addView(aboutCard);
        TextView oldOption=uiOption(c);c.refresh(Texts.OPTIONS);
        assert c.rendered.equals(Arrays.asList(Texts.OPTIONS));assert c.about.getChildAt(0)==aboutCard;
        assert c.options.getChildAt(0)!=oldOption&&c.options.getChildAt(0).focused;
        c.texturesExpanded=true;Work.current=new Work.Job(Texts.TEXTURES);
        assert c.redraw(c.textures,Texts.TEXTURES).visibility==View.GONE;
        assert c.work.parent==c.textures.getChildAt(0);
        Object old=c.work.parent;c.redraw(c.textures,Texts.TEXTURES);
        assert c.work.parent==c.textures.getChildAt(0)&&c.work.parent!=old;
        assert c.redraw(c.files,Texts.GAME_FILES).visibility==View.VISIBLE;
        GroupUiCheck reopened=new GroupUiCheck();reopened.redraw(reopened.textures,Texts.TEXTURES);
        assert reopened.work.parent==reopened.textures.getChildAt(0);
        Work.current=new Work.Job(Texts.SPACE);c.redraw(c.space,Texts.SPACE);
        assert c.work.parent==c.space.getChildAt(0);
        Work.current.finished=true;
        assert c.redraw(c.space,Texts.SPACE).visibility==View.VISIBLE;
        Work.current=null;c.busy="searching";c.busySection=Texts.GAME_FILES;
        assert c.redraw(c.files,Texts.GAME_FILES).visibility==View.GONE;
        c.busy=null;assert c.redraw(c.files,Texts.GAME_FILES).visibility==View.VISIBLE;
        c.badge("gles",true,null,Texts.TEX_ALL_SUPPORTED,c.ui.good);
        c.badge("gles",false,null,Texts.TEX_MISSING,c.ui.error);
        c.gpu.probed=false;c.badge("gles",true,null,Texts.TEX_UNCHECKED,c.ui.muted);c.gpu.probed=true;
        c.badge("vulkan",false,"111",Texts.TEX_ALL_SUPPORTED,c.ui.good);
        c.badge("vulkan",true,"101",Texts.TEX_MISSING,c.ui.error);
        c.badge("turnip",false,"111",Texts.TEX_ALL_SUPPORTED,c.ui.good);
        c.badge("turnip",true,null,Texts.TEX_UNCHECKED,c.ui.muted);
        GroupUiCheck errors=new GroupUiCheck();errors.deferBackground=true;
        errors.note(Texts.GAME_FILES,"first error",true);errors.note(Texts.TEXTURES,"latest error",true);
        errors.pendingWrites.get(1).run();errors.pendingWrites.get(0).run();
        assert State.values.getProperty("lastError").equals("latest error") : "late background writes must keep the latest error";
        GroupUiCheck startup=new GroupUiCheck();startup.gpu=null;startup.spec.textureBackend="";startup.initializing=true;
        startup.autoLaunchPending=startup.playRequestedPending=true;
        assert !startup.launchWhenReady()&&startup.autoCalls==0&&startup.requestedCalls==0;
        startup.initializing=false;
        startup.scanningFiles=true;
        assert !startup.launchWhenReady()&&startup.autoCalls==0&&startup.requestedCalls==0;
        assert !startup.playReady() : "a pending file check must finish before Play";
        startup.scanningFiles=false;
        assert startup.effectiveRenderer(startup.selected).equals("selected");
        int evaluated=Renderers.evaluations;
        assert !startup.launchWhenReady()&&startup.autoCalls==1&&startup.requestedCalls==1;
        assert Renderers.evaluations==evaluated : "GLES-only starts must not wait for the GPU probe";
        startup.spec.selected.kind="vulkan";startup.autoLaunchPending=startup.playRequestedPending=true;
        assert !startup.launchWhenReady()&&startup.autoLaunchPending;
        startup.onUserInteraction();startup.gpu=new Gpu();startup.launchWhenReady();
        assert startup.autoCalls==1&&startup.requestedCalls==1 : "a late probe must not launch after user input";
        startup.autoLaunchPending=true;startup.autoResult=true;
        assert startup.launchWhenReady()&&startup.autoCalls==2;
        startup.launchWhenReady();assert startup.autoCalls==2 : "startup launch is consumed once";
        GroupUiCheck folders=new GroupUiCheck();
        Spec.Distribution hof=new Spec.Distribution(),toe=new Spec.Distribution();hof.id="hof";toe.id="toe";
        hof.parts.add(new Spec.Part());toe.parts.add(new Spec.Part());
        folders.spec.distributions.add(hof);folders.spec.distributions.add(toe);
        folders.pickFolder(hof);
        assert folders.selected==hof&&folders.folderDistribution.equals("hof")&&folders.pickedRoot.equals(new File("/games/hof"));
        Storage.access=false;folders.picked=0;folders.pickFolder(hof);
        assert folders.folderPermissionPending&&folders.picked==0&&Storage.requested==1;
        folders.selected=toe;folders.resumeFolderPicker();assert folders.picked==0;
        Storage.access=true;folders.resumeFolderPicker();
        assert folders.selected==hof&&folders.folderDistribution.equals("hof")&&!folders.folderPermissionPending;
        assert folders.picked==Pickers.FOLDER&&folders.pickedRoot.equals(new File("/games/hof"));
        GroupUiCheck guided=new GroupUiCheck();guided.spec.distributions.add(guided.selected);
        GroupUiCheck palettes=new GroupUiCheck();Spec.Distribution winter=new Spec.Distribution();winter.id="winter";
        palettes.selected.theme=new Object();winter.theme=new Object();
        palettes.spec.distributions.add(palettes.selected);palettes.spec.distributions.add(winter);
        palettes.refresh(Texts.PLAY);
        assert button((LinearLayout)palettes.distributions.getChildAt(0),Texts.PLAY).style==palettes.selected.theme;
        assert button((LinearLayout)palettes.distributions.getChildAt(1),Texts.PLAY).style==winter.theme;
        GroupUiCheck content=new GroupUiCheck();content.filesExpanded=true;
        for(String id:Arrays.asList("hof","vanilla","toe")){
            Spec.Distribution d=new Spec.Distribution();d.id=id;Spec.Part p=new Spec.Part();
            p.folderGroup=id.equals("toe")?"":"gold";p.folderTitle=id.equals("toe")?"Tribes":"Heroes V + Hammers";
            p.userFolders.put("UserMODs","Mods");p.userFolders.put("Maps",null);p.userFolders.put("UserCampaigns",null);
            d.parts.add(p);content.spec.distributions.add(d);content.selected=d;
        }
        content.refresh(Texts.GAME_FILES);
        assert textCount(content.files,"/games/gold")==2 : "one shared root and one shared mods path";
        assert textCount(content.files,"/games/toe")==2 : "show the other chosen root regardless of selection";
        assert textCount(content.files,"/UserMODs")==2;
        assert textCount(content.files,"/Maps")==0&&textCount(content.files,"/UserCampaigns")==0;
        guided.selected.parts.add(new Spec.Part());guided.selected.ready=false;
        guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert guided.filesExpanded&&guided.promptedFiles.equals(guided.selected.id);
        LinearLayout gameCard=(LinearLayout)guided.distributions.getChildAt(0);
        assert gameCard.getChildCount()==4 : "game card contains only title, notice, readiness and Play";
        assert ((TextView)gameCard.getChildAt(2)).text.contains(Integer.toString(Texts.CHOOSE_GAME_FILES));
        assert !((TextView)gameCard.getChildAt(2)).text.contains("/games/");
        assert button(guided.distributions,Texts.FOLDER)==null&&button(guided.distributions,Texts.RETRY_CHECK)==null;
        assert !button(guided.distributions,Texts.PLAY).enabled&&button(guided.distributions,Texts.PLAY).effect==0;
        assert button(guided.files,Texts.FOLDER).effect==1&&button(guided.files,Texts.ARCHIVE).effect==1;
        assert button(guided.files,Texts.RETRY_CHECK)!=null;
        header(guided.files).click.set(false);guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert !guided.filesExpanded : "rechecking must respect manual folding";
        guided.initializing=true;guided.refresh(Texts.GAME_FILES);guided.initializing=false;
        guided.initializing=true;guided.refresh(Texts.PLAY);
        assert button(guided.distributions,Texts.PLAY).enabled : "startup must accept a deferred Play request";
        Storage.access=false;guided.refresh(Texts.PLAY);
        assert !button(guided.distributions,Texts.PLAY).enabled : "storage permission is still required";
        Storage.access=true;guided.initializing=false;
        guided.refresh(Texts.GAME_FILES);assert !guided.filesExpanded : "startup/rotation must preserve a consumed prompt";
        assert guided.renderer.getChildCount()==0 && guided.texturesBox.getChildCount()==0 && guided.options.getChildCount()==0 : "game settings hidden before files are found";
        guided.selected.ready=true;guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert guided.gameSettingsVisible : "successful file discovery reveals game settings";
        assert !guided.filesExpanded&&guided.promptedFiles==null;
        assert button(guided.distributions,Texts.PLAY).enabled&&button(guided.distributions,Texts.PLAY).effect==2;
        Work.current=new Work.Job(Texts.TEXTURES);guided.refresh(Texts.PLAY);
        assert !button(guided.distributions,Texts.PLAY).enabled : "base conversion still blocks Play";
        Work.current.background=true;guided.refresh(Texts.PLAY);
        assert button(guided.distributions,Texts.PLAY).enabled : "mod conversion permits Play";
        Work.current=null;
        assert button(guided.files,Texts.FOLDER)==null : "ready data leaves the files body folded";
        button(guided.distributions,Texts.PLAY).click.run();guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert ((LinearLayout)guided.distributions.getChildAt(0)).getChildCount()==4 : "no duplicate actions after play/reopen";
        guided.selected.ready=false;guided.spec.gogInstaller="installer.exe";guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert guided.filesExpanded&&button(guided.files,Texts.GOG_IMPORT).effect==1;
        button(guided.files,Texts.ARCHIVE).click.run();assert guided.picked==Pickers.ZIP;
        button(guided.files,Texts.RETRY_CHECK).click.run();assert guided.filesExpanded;
        guided.busy="importing";guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert !button(guided.files,Texts.FOLDER).enabled&&!button(guided.files,Texts.ARCHIVE).enabled;
        guided.busy=null;guided.selected.ready=true;Storage.access=false;guided.refresh(Texts.PLAY);
        assert !button(guided.distributions,Texts.PLAY).enabled&&button(guided.distributions,Texts.PLAY).effect==0;
        Storage.access=true;guided.selected.ready=false;guided.selected.running=true;
        guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert button(guided.distributions,Texts.RETURN).enabled&&button(guided.distributions,Texts.RETURN).effect==2;
        guided.selected.running=false;guided.selected.present=false;guided.refresh(Texts.GAME_FILES);
        assert !guided.filesExpanded : "an absent game activity must not request data";
        Spec.Distribution other=new Spec.Distribution();other.id="other";other.ready=false;
        Spec.Part fixed=new Spec.Part();fixed.fixed=true;other.parts.add(fixed);other.parts.add(new Spec.Part());
        guided.spec.distributions.add(other);guided.selected=other;guided.refresh(Texts.PLAY,Texts.GAME_FILES);
        assert guided.filesExpanded&&guided.promptedFiles.equals("other") : "a newly selected incomplete edition gets guidance";
        assert button(guided.files,Texts.FOLDER).effect==1 : "mixed fixed/movable parts still allow folder selection";
        other.parts.remove(1);guided.refresh(Texts.GAME_FILES);
        assert button(guided.files,Texts.IMPORT_FOLDER).effect==1&&button(guided.files,Texts.IMPORT_ARCHIVE).effect==1;
        System.out.println("PASS group UI and startup: folding, status/progress, DXT, delayed autostart, missing-data guidance, ready Play, no duplicate folder/path/recheck row");
    }
}
'''
    path = folder / "GroupUiCheck.java"
    program = program.replace("/* DXT SUPPORT */", method(launch, "static Long textureCaps(").replace("Context context", "Object context"))
    program = program.replace("/* BLOCKS PLAY */", method(work, "static boolean blocksPlay("))
    formats = (root / "android/src/port/launcher/TextureFormats.java").read_text(encoding="utf-8")
    path.write_text(program + "\n" + formats[formats.index("final class TextureFormats"):], encoding="utf-8")
    java = Path(os.environ["JAVA_HOME"]) / "bin"
    for command in ([java / "javac.exe", "--release", "8", "-encoding", "UTF-8", "-d", folder, path],
                    [java / "java.exe", "-ea", "-cp", folder, "GroupUiCheck"]):
        subprocess.run(list(map(str, command)), check=True)
    return True


if __name__ == "__main__":
    root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="launcher-group-ui-") as temporary:
        check(root, Path(temporary))
