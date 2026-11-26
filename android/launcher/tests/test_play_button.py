"""Execute the real button drawing code with a recording Canvas on the JVM."""
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def extract(source, signature):
    match = re.search(r"^    " + re.escape(signature) + r"[^\n]*\{.*?^    }", source, re.M | re.S)
    assert match, signature
    return match.group()


STUBS = r'''
import java.util.*;
class Context {static final String SENSOR_SERVICE="sensor";Object getContentResolver(){return this;}Object getSystemService(String name){return null;}}
interface SensorEventListener {void onSensorChanged(SensorEvent event);void onAccuracyChanged(Sensor sensor,int accuracy);}
class Sensor {static final int TYPE_GRAVITY=9,TYPE_ACCELEROMETER=1,TYPE_GYROSCOPE=4;int getType(){return 9;}}
class SensorEvent {Sensor sensor=new Sensor();float[] values={0,9.8f,0};}
class SensorManager {static final int SENSOR_DELAY_GAME=1;Sensor getDefaultSensor(int type){return null;}
    void registerListener(SensorEventListener owner,Sensor sensor,int delay){}void unregisterListener(SensorEventListener owner){}}
class Surface {static final int ROTATION_0=0,ROTATION_90=1,ROTATION_180=2,ROTATION_270=3;}
class Display {int getRotation(){return 0;}}
class View {
    static final int VISIBLE=0;boolean enabled=true,focus=true,shown=true;int visibility,width=240,height=60,frames,invalidations;
    Drawable background;Context context;
    View(Context c){context=c;}Context getContext(){return context;}
    int getWidth(){return width;}int getHeight(){return height;}boolean isEnabled(){return enabled;}
    boolean hasWindowFocus(){return focus;}int getWindowVisibility(){return visibility;}boolean isShown(){return shown;}
    void invalidate(){invalidations++;}void postInvalidateDelayed(long ms){assert ms==33;frames++;}
    protected void onSizeChanged(int w,int h,int ow,int oh){}
    boolean isAttachedToWindow(){return true;}protected void onAttachedToWindow(){}protected void onDetachedFromWindow(){}
    Display getDisplay(){return null;}
    void resize(int w,int h){width=w;height=h;onSizeChanged(w,h,0,0);}
    public void onWindowFocusChanged(boolean f){focus=f;}
    protected void onWindowVisibilityChanged(int v){visibility=v;}
    void setBackground(Drawable d){background=d;}void setFocusable(boolean b){}
    interface Click {void click(View v);}Click clickListener;void setOnClickListener(Click c){clickListener=c;}
}
class TextView extends View {
    int textColour;TextView(Context c){super(c);}void setText(String v){}void setTag(Object v){}
    void setGravity(int v){}void setTextSize(int v){}void setTypeface(Object v){}void setTextColor(int v){textColour=v;}
    void setMinHeight(int v){}void setPadding(int a,int b,int c,int d){}
    protected void onDraw(Canvas c){c.textLast=true;assert !c.clipped;}
}
class Button extends TextView {Button(Context c){super(c);}}
class Color {
    static final int TRANSPARENT=0,WHITE=0xffffffff,BLACK=0xff000000;
    static int parseColor(String s){if(!s.matches("#[0-9a-fA-F]{6}([0-9a-fA-F]{2})?"))throw new IllegalArgumentException();
        return (int)Long.parseLong(s.substring(1),16)|(s.length()==7?0xff000000:0);}
}
class JSONObject extends HashMap<String,Object> {
    JSONObject putColour(String k,String v){put(k,v);return this;}
    String optString(String k,String fallback){return containsKey(k)?String.valueOf(get(k)):fallback;}
}
class Gravity {static final int CENTER=0;}
class Drawable {}
class GradientDrawable extends Drawable {
    int fill,stroke;void setColor(int c){fill=c;}void setStroke(int w,int c){stroke=c;}void setCornerRadius(int r){}
}
class ColorStateList {static ColorStateList valueOf(int c){return new ColorStateList();}}
class RippleDrawable extends Drawable {
    final GradientDrawable content;RippleDrawable(ColorStateList c,GradientDrawable d,GradientDrawable mask){content=d;}
}
class Shader {enum TileMode {CLAMP}}
class Matrix {void setTranslate(float x,float y){}}
class LinearGradient extends Shader {
    int[] colours;LinearGradient(float a,float b,float c,float d,int[] e,Object f,TileMode g){colours=e;}
    void setLocalMatrix(Matrix m){}
}
class Path {
    enum Direction {CW}int width,height;final List<Float> vertices=new ArrayList<>();void reset(){vertices.clear();}
    void moveTo(float x,float y){vertices.add(x);vertices.add(y);}void lineTo(float x,float y){moveTo(x,y);}void close(){}
    void addRoundRect(float l,float t,float r,float b,int x,int y,Direction d){width=(int)r;height=(int)b;}
}
class Paint {
    static final int ANTI_ALIAS_FLAG=1;enum Style {STROKE,FILL}int colour;Shader shader;
    Paint(int flags){}void setColor(int c){colour=c;}void setAlpha(int a){assert a>=0&&a<=255;colour=(colour&0xffffff)|(a<<24);}
    void setStyle(Style s){}void setStrokeWidth(int w){}void setShader(Shader s){shader=s;}
}
class Canvas {
    boolean clipped,textLast;int glow,particle,circles,lines,sheens;Path path;String positions="";
    final List<float[]> points=new ArrayList<>(),strokes=new ArrayList<>();
    final List<List<Float>> paths=new ArrayList<>();final List<Integer> fills=new ArrayList<>();
    int save(){return 1;}void clipPath(Path p){path=p;assert p.width>0&&p.height>0;clipped=true;}
    void restoreToCount(int n){assert clipped;clipped=false;}
    void drawRoundRect(float a,float b,float c,float d,int e,int f,Paint p){assert clipped;glow=p.colour&0xffffff;}
    void drawRect(float a,float b,float c,float d,Paint p){assert clipped&&p.shader!=null;sheens++;
        LinearGradient gradient=(LinearGradient)p.shader;assert (gradient.colours[1]>>>24)==40;}
    void drawCircle(float x,float y,float r,Paint p){assert clipped&&p.shader==null&&r>=0;
        assert x>=0&&x<=path.width&&y>=0&&y<=path.height;circles++;particle=p.colour&0xffffff;positions+=x+","+y+","+r+";";points.add(new float[]{x,y,r});}
    void drawLine(float a,float b,float c,float d,Paint p){assert clipped;lines++;strokes.add(new float[]{a,b,c,d});}
    void drawPath(Path path,Paint paint){assert clipped&&paint.shader==null;
        paths.add(new ArrayList<>(path.vertices));fills.add(paint.colour);positions+=path.vertices.toString()+paint.colour;}
}
class Build {static class VERSION {static int SDK_INT=26;}}
class ValueAnimator {static boolean enabled=true;static boolean areAnimatorsEnabled(){return enabled;}}
class Settings {static class Global {static final String ANIMATOR_DURATION_SCALE="scale";static float scale=1;
    static float getFloat(Object r,String key,float fallback){return scale;}}}
class SystemClock {static long now=900;static long uptimeMillis(){return now;}}
'''

DRAW_CHECKS = r'''
    static Canvas draw(TextView button){button.frames=0;Canvas c=new Canvas();button.onDraw(c);assert c.textLast;return c;}
    static void motion(TextView b,int glow,int particles){
        motion(b,glow,particles,6);
    }
    static void motion(TextView b,int glow,int particles,int lineCount){
        b.resize(240,60);Build.VERSION.SDK_INT=26;ValueAnimator.enabled=true;
        for(long time:new long[]{0,900,1800,2700,3599}){
            SystemClock.now=time;Canvas c=draw(b);assert c.circles==6&&c.lines==lineCount&&c.sheens==1;
            assert c.glow==(glow&0xffffff)&&c.particle==(particles&0xffffff);assert b.frames==1;
        }
        ValueAnimator.enabled=false;String frozen=draw(b).positions;assert b.frames==0;
        SystemClock.now=1777;assert draw(b).positions.equals(frozen)&&b.frames==0;
        Build.VERSION.SDK_INT=25;ValueAnimator.enabled=true;Settings.Global.scale=0;
        assert draw(b).positions.equals(frozen)&&b.frames==0;
        Settings.Global.scale=1;draw(b);assert b.frames==1;
        b.enabled=false;assert draw(b).circles==0&&b.frames==0;b.enabled=true;
        b.onWindowFocusChanged(false);draw(b);assert b.frames==0;
        b.onWindowFocusChanged(true);draw(b);assert b.frames==1;
        b.onWindowVisibilityChanged(8);draw(b);assert b.frames==0;
        b.onWindowVisibilityChanged(0);b.shown=false;draw(b);assert b.frames==0;
        b.shown=true;b.resize(48,32);assert draw(b).circles==6&&b.frames==1;
    }
'''


def run(folder, body):
    folder.mkdir(parents=True, exist_ok=True)
    source = folder / "ButtonEffectCheck.java"
    source.write_text(STUBS + body, encoding="utf-8")
    java = Path(os.environ["JAVA_HOME"]) / "bin"
    subprocess.run([str(java / "javac.exe"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(folder), str(source)], check=True)
    subprocess.run([str(java / "java.exe"), "-ea", "-cp", str(folder), "ButtonEffectCheck"], check=True)


def check(root, folder):
    source = (root / "android/src/port/launcher/Ui.java").read_text(encoding="utf-8")
    drawing = source[source.index("@Override protected void onDraw(Canvas canvas)"):source.index("            super.onDraw(canvas);")]
    assert "nextFloat" not in drawing and "ThreadLocalRandom" not in drawing and "new " not in drawing
    signatures = ["private static int colour(", "static int parse(", "static float waterLevel(",
                  "TextView button(String value, int kind, Runnable action)",
                  "TextView button(String value, int kind, JSONObject theme, Runnable action)",
                  "void attention(", "private final class ActionButton"]
    # The one-line helper has no separate closing line.
    methods = next(line for line in source.splitlines() if line.startswith("    private static int colour(")) + "\n"
    methods += "\n".join(extract(source, s) for s in signatures[1:])
    methods = methods.replace("private final class ActionButton", "final class ActionButton")
    methods = methods.replace("android.content.Context.SENSOR_SERVICE", "Context.SENSOR_SERVICE")
    body = r'''
class Ui {
    final Context activity=new Context();final Object bold=new Object();
    static final int PRIMARY=0,SECONDARY=1,QUIET=2;
    final int accent=0xffe8742a,accentDark=0xff9a4a16,primaryFill=0xff3a2414,text=0xfff2f4f7,muted=0xffa7afbc,cell=0xff262a33;
    final int playGlow=0xffe0a9d4,playParticles=0xfffadff6,playFill=primaryFill;
    final String playParticleStyle;
    Ui(){this("magic");}Ui(String style){playParticleStyle=style;}
    int dp(float v){return Math.round(v);}
''' + methods + r'''
}
public class ButtonEffectCheck {
''' + DRAW_CHECKS + r'''
    static TextView styled(Ui ui,String style){
        JSONObject theme=new JSONObject();theme.put("playParticleStyle",style);
        TextView b=ui.button(style,Ui.PRIMARY,theme,()->{});ui.attention(b,true);b.resize(240,60);return b;
    }
    static void initialPhase(TextView b,float phase)throws Exception{
        java.lang.reflect.Field f=b.getClass().getDeclaredField("particlePhase");f.setAccessible(true);
        Arrays.fill((float[])f.get(b),phase);
    }
    static void shapesAndMotion(TextView magic,TextView snow,TextView embers)throws Exception{
        Build.VERSION.SDK_INT=26;ValueAnimator.enabled=true;SystemClock.now=0;
        for(TextView b:new TextView[]{magic,snow,embers})initialPhase(b,0.1f);
        Canvas m=draw(magic),s=draw(snow),e=draw(embers);
        assert m.lines==24&&s.lines==18&&e.lines==6;
        float[] mh=m.strokes.get(0),mv=m.strokes.get(1),md=m.strokes.get(2);
        assert mh[1]==mh[3]&&mv[0]==mv[2]&&md[0]!=md[2]&&md[1]!=md[3] : "magic has an eight-point star";
        float[] sh=s.strokes.get(0),sd=s.strokes.get(1),su=s.strokes.get(2);
        assert sh[1]==sh[3]&&sd[0]<sd[2]&&sd[1]<sd[3]&&su[0]<su[2]&&su[1]>su[3] : "snow has three six-point axes";
        float[] tail=e.strokes.get(0);assert tail[0]==tail[2]&&tail[1]>e.points.get(0)[1]&&tail[3]>tail[1] : "embers have a short tail behind the rising core";
        SystemClock.now=180;Canvas m2=draw(magic),s2=draw(snow),e2=draw(embers);
        for(int i=0;i<6;i++){
            assert s2.points.get(i)[1]>s.points.get(i)[1] : "snow falls";
            assert e2.points.get(i)[1]<e.points.get(i)[1] : "embers rise";
            assert m2.points.get(i)[0]!=m.points.get(i)[0] : "magic floats sideways";
        }
        SystemClock.now=1800;assert draw(magic).points.get(0)[1]<m2.points.get(0)[1] : "magic oscillates instead of sharing linear snow/ember motion";
    }
    static void independentStarts(Ui ui){
        SystemClock.now=900;Build.VERSION.SDK_INT=26;ValueAnimator.enabled=true;
        Set<String> positions=new HashSet<>();Set<Float> x=new HashSet<>(),y=new HashSet<>();
        for(String style:new String[]{"magic","snow","embers"})for(int i=0;i<32;i++){
            TextView b=styled(ui,style);Canvas initial=draw(b);
            assert positions.add(initial.positions) : "constructors at one clock tick must get independent starts";
            x.add(initial.points.get(0)[0]);y.add(initial.points.get(0)[1]);
            assert initial.positions.equals(draw(b).positions) : "drawing does not resample the random state";
        }
        assert x.size()>1&&y.size()>1 : "both initial position and phase must vary";
    }
    static void plumbobs()throws Exception{
        Ui ui=new Ui("plumbob");
        JSONObject theme=new JSONObject().putColour("playParticles","#74D84F");
        TextView b=ui.button("Play",Ui.PRIMARY,theme,()->{});ui.attention(b,true);b.resize(240,60);
        Build.VERSION.SDK_INT=29;ValueAnimator.enabled=true;initialPhase(b,.25f);
        for(long time:new long[]{0,900,1800,2700,3599}){
            SystemClock.now=time;Canvas c=draw(b);
            assert c.paths.size()==30&&c.circles==0&&c.lines==0&&c.sheens==1&&b.frames==1;
            for(int i=0;i<30;i+=5){
                List<Float> shadow=c.paths.get(i),base=c.paths.get(i+1),light=c.paths.get(i+2),top=c.paths.get(i+3),dark=c.paths.get(i+4);
                assert shadow.size()==8&&base.size()==8&&light.size()==6&&top.size()==6&&dark.size()==6;
                float x=base.get(0),y=base.get(3),h=(base.get(5)-base.get(1))/2,w=(base.get(2)-base.get(6))/2;
                assert h>=5.25f&&h<=7.001f&&Math.abs(w/h-.6f)<.0001 : "upright elongated diamond";
                assert base.get(4)==x&&Math.abs(base.get(1)-(y-h))<.0001&&base.get(7)==y;
                for(int j=0;j<8;j++)assert Math.abs(shadow.get(j)-base.get(j)-1)<.0001 : "offset silhouette shadow";
                assert light.get(0)==x&&Math.abs(light.get(2)-base.get(6))<.0001&&light.get(4)==x;
                assert top.get(0)==x&&top.get(2)==x&&Math.abs(top.get(4)-base.get(2))<.0001;
                assert dark.get(0)==x&&dark.get(2)==x&&Math.abs(dark.get(3)-base.get(5))<.0001&&Math.abs(dark.get(4)-base.get(2))<.0001;
                assert (c.fills.get(i)&0xffffff)==0&&(c.fills.get(i+1)&0xffffff)==0x74d84f;
                assert (c.fills.get(i+2)&0xffffff)==0xb8f580&&(c.fills.get(i+3)&0xffffff)==0x56bf35;
                assert (c.fills.get(i+4)&0xffffff)==0x267d22;
                int alpha=c.fills.get(i+1)>>>24;
                assert alpha<=220&&(c.fills.get(i)>>>24)<=70;
                assert (c.fills.get(i+2)>>>24)==alpha&&(c.fills.get(i+3)>>>24)==alpha&&(c.fills.get(i+4)>>>24)==alpha;
            }
        }
        SystemClock.now=0;String first=draw(b).positions;SystemClock.now=180;assert !draw(b).positions.equals(first);
        ValueAnimator.enabled=false;String frozen=draw(b).positions;assert b.frames==0;
        SystemClock.now=1777;assert draw(b).positions.equals(frozen)&&b.frames==0;
        ValueAnimator.enabled=true;b.enabled=false;assert draw(b).paths.isEmpty()&&b.frames==0;b.enabled=true;
        b.onWindowFocusChanged(false);draw(b);assert b.frames==0;b.onWindowFocusChanged(true);draw(b);assert b.frames==1;
        b.onWindowVisibilityChanged(8);draw(b);assert b.frames==0;b.onWindowVisibilityChanged(0);
        b.shown=false;draw(b);assert b.frames==0;b.shown=true;b.resize(48,32);assert draw(b).paths.size()==30;
        TextView inherited=styled(ui,"unknown");assert draw(inherited).paths.size()==30;
        TextView override=styled(new Ui(),"plumbob");assert draw(override).paths.size()==30;
    }
    static void uniformPlumbobs(){
        Build.VERSION.SDK_INT=29;ValueAnimator.enabled=true;
        for(int sample=0;sample<16;sample++){
            TextView b=styled(new Ui(),"plumbob");
            for(int width:new int[]{64,240,960}){
                b.resize(width,60);
                for(long time=0;time<3600;time+=150){
                    SystemClock.now=time;Canvas c=draw(b);assert c.paths.size()==30;
                    for(int i=0;i<6;i++){
                        float x=c.paths.get(i*5+1).get(0);
                        assert x>width*i/6f&&x<width*(i+1)/6f : "one plumbob in every sixth of the button, including both halves";
                    }
                }
            }
        }
    }
    public static void main(String[] args)throws Exception{
        Ui ui=new Ui();TextView inherited=ui.button("Play",Ui.PRIMARY,()->{});
        ui.attention(inherited,true);assert inherited.textColour==ui.text;motion(inherited,ui.playGlow,ui.playParticles,24);
        JSONObject winter=new JSONObject().putColour("primaryFill","#163044").putColour("accentDark","#6AADD0")
            .putColour("playGlow","#A7E2F4").putColour("playParticles","#F1FCFF");
        winter.put("playParticleStyle","snow");
        TextView hof=ui.button("HoF",Ui.PRIMARY,winter,()->{});ui.attention(hof,true);
        GradientDrawable background=((RippleDrawable)hof.background).content;
        assert background.fill==0xff163044&&background.stroke==0xff6aadd0;
        motion(hof,0xffa7e2f4,0xfff1fcff,18);motion(inherited,ui.playGlow,ui.playParticles,24);
        JSONObject fire=new JSONObject().putColour("playGlow","#F2AD58").putColour("playParticles","#FFE0A4");fire.put("playParticleStyle","embers");
        TextView toe=ui.button("ToE",Ui.PRIMARY,fire,()->{});ui.attention(toe,true);motion(toe,0xfff2ad58,0xffffe0a4,6);
        TextView partial=ui.button("Partial",Ui.PRIMARY,new JSONObject().putColour("playGlow","#123456"),()->{});
        ui.attention(partial,true);motion(partial,0xff123456,ui.playParticles,24);
        assert ((RippleDrawable)partial.background).content.fill==ui.primaryFill;
        assert Ui.parse("invalid",37)==37&&Ui.parse("",41)==41;
        ui.attention(partial,false);assert draw(partial).circles==0&&partial.frames==1;
        TextView quiet=ui.button("Other",Ui.SECONDARY,()->{});assert draw(quiet).circles==0&&quiet.frames==0;
        Ui globalSnow=new Ui("snow");TextView inheritedSnow=globalSnow.button("Global snow",Ui.PRIMARY,()->{});globalSnow.attention(inheritedSnow,true);
        motion(inheritedSnow,globalSnow.playGlow,globalSnow.playParticles,18);
        TextView invalid=styled(globalSnow,"unknown");motion(invalid,globalSnow.playGlow,globalSnow.playParticles,18);
        independentStarts(ui);shapesAndMotion(styled(ui,"magic"),styled(ui,"snow"),styled(ui,"embers"));plumbobs();uniformPlumbobs();
        int[] clicks={0};TextView clickable=ui.button("Play",Ui.PRIMARY,fire,()->clicks[0]++);ui.attention(clickable,true);clickable.clickListener.click(clickable);assert clicks[0]==1;
        System.out.println("PASS Play button: magic/snow/embers and faceted plumbobs with offset shadows, motion, independent starts, colours, inheritance, clipping, reduced motion, visibility and click");
    }
}
'''
    run(folder / "play-button", body)
    module = importlib.util.spec_from_file_location("play_button_launcher", root / "tools/launcher.py")
    launcher = importlib.util.module_from_spec(module)
    module.loader.exec_module(launcher)
    spec = json.loads((root / "examples/homm5.port.json").read_text(encoding="utf-8"))
    spec["theme"] = {"playGlow": "#A7E2F4", "playParticles": "#F1FCFF", "playParticleStyle": "magic"}
    spec["distributions"][0]["theme"] = {"primaryFill": "#163044", "accentDark": "#6aADD0", "playParticleStyle": "snow"}
    before = json.dumps(spec, sort_keys=True)
    launcher.validate(spec)
    assert json.dumps(spec, sort_keys=True) == before
    for scope, key in ((spec, "playGlow"), (spec, "playParticles"), (spec["distributions"][0], "primaryFill"),
                       (spec["distributions"][0], "accentDark"), (spec["distributions"][0], "playGlow"),
                       (spec["distributions"][0], "playParticles")):
        saved = scope["theme"]
        for bad in (None, [], "#123456", {key: "#123"}, {key: "#80123456"}, {key: 123456}, {key: "red"}):
            scope["theme"] = bad
            try:
                launcher.validate(spec)
            except launcher.SpecError:
                pass
            else:
                raise AssertionError(f"invalid theme accepted: {bad!r}")
        scope["theme"] = saved
    for scope in (spec, spec["distributions"][0]):
        saved = scope["theme"]
        for style in ("magic", "snow", "embers", "water", "plumbob"):
            scope["theme"] = dict(saved, playParticleStyle=style)
            launcher.validate(spec)
        for bad in (None, 1, True, [], {}, "", "fire", "Snow"):
            scope["theme"] = dict(saved, playParticleStyle=bad)
            try:
                launcher.validate(spec)
            except launcher.SpecError:
                pass
            else:
                raise AssertionError(f"invalid particle style accepted: {bad!r}")
        scope["theme"] = saved
    return True


def check_legacy(project, folder):
    """The same motion checks for the two independent launcher implementations."""
    stronghold = project.name == "stronghold_crusader"
    relative = "org/stronghold/port/Theme.java" if stronghold else "org/thevoid/port/Launcher.java"
    source = (project / "android/app/src" / relative).read_text(encoding="utf-8")
    colours = extract(source, "static int[] playColours(")
    button = extract(source, "private static final class PlayButton" if stronghold else "private final class PlayButton")
    button = button.replace("private static final class", "static final class").replace("private final class", "final class")
    button = button.replace("android.provider.Settings", "Settings")
    owner = "class Theme {static int dp(Context c,float v){return Math.round(v);}" if stronghold else "class Launcher extends Context {int dp(float v){return Math.round(v);}"
    tests = r'''
        for(String edition:new String[]{"classic","extreme","stronghold"}){
            int[] c=Theme.playColours(edition);Theme.PlayButton b=new Theme.PlayButton(new Context(),edition);
            assert b.fill==c[0]&&b.stroke==c[1];motion(b,c[2],c[3]);
        }
        assert Theme.playColours("classic")[0]!=Theme.playColours("extreme")[0];
        assert Theme.playColours("classic")[0]!=Theme.playColours("stronghold")[0];
''' if stronghold else r'''
        Launcher owner=new Launcher();Launcher.PlayButton b=owner.new PlayButton();
        for(String library:new String[]{"void","void_tension","void"}){
            b.style(library);int[] c=Launcher.playColours(library);
            GradientDrawable bg=(GradientDrawable)b.background;assert bg.fill==c[0]&&bg.stroke==c[1];
            int before=b.invalidations;b.style(library);assert before==b.invalidations;
            motion(b,c[2],c[3]);
        }
        assert Launcher.playColours("void")[0]!=Launcher.playColours("void_tension")[0];
'''
    body = owner + colours + button + "}\npublic class ButtonEffectCheck {\n" + DRAW_CHECKS
    body += "public static void main(String[] args){" + tests + '\nSystem.out.println("PASS edition palettes and motion");}}'
    run(folder / project.name, body)
    return True


if __name__ == "__main__":
    root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="play-button-") as temporary:
        if root.name in ("stronghold_crusader", "the_void"):
            check_legacy(root, Path(temporary))
        else:
            check(root, Path(temporary))
