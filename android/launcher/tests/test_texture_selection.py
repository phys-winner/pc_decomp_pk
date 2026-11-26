"""Texture support and conversion by the selected renderer (owner's requests of 24 November 2026, evening):

1. One short green line "All the game's textures are supported" where the launcher states a renderer's texture
   support and it samples every format the game needs (RendererInfo, the renderer row; the Textures header is
   checked by test_group_ui). Unknown support keeps its own wording.
2. Selective conversion: a selective() backend converts only the formats the selected renderer lacks; the
   offer names what is converted; the cache's covered formats are recorded so that a renderer change offers
   only what the cache does not cover; a backend that converts everything keeps today's behaviour and says so.
Plain-Java parts run with the base's classes; LauncherActivity's offer runs with small stand-ins."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import test_renderer_failure as shared


CHECK = r'''package port.launcher;

import java.util.Arrays;
import java.util.Collections;
import java.util.List;

public final class TextureSelectionCheck {
    private static int checks, failures;

    private static void check(boolean condition, String what) {
        ++checks;
        if (!condition) { ++failures; System.out.println("FAIL " + what); }
    }

    private static long mask(String... names) {
        long m = 0;
        for (String name : names) m |= 1L << TextureFormats.index(name);
        return m;
    }

    public static void main(String[] args) {
        java.util.Locale.setDefault(java.util.Locale.ENGLISH);
        Texts.reset();
        List<String> dxt = TextureFormats.DXT, etc = Arrays.asList("ETC2_RGB", "ETC2_RGBA"), with = new java.util.ArrayList<>(dxt);
        with.addAll(etc);
        long all = mask("DXT1", "DXT3", "DXT5", "ETC2_RGB", "ETC2_RGBA");
        check(RendererInfo.allSupported(all, dxt), "every original format sampled");
        check("Textures · All the game's textures are supported".equals(RendererInfo.textures(null, all, with, dxt)),
            "one short line: " + RendererInfo.textures(null, all, with, dxt));
        check("Textures · All the game's textures are supported".equals(RendererInfo.textures(null, mask("DXT1", "DXT3", "DXT5"), with, dxt)),
            "the game's own formats decide, not the converter's output formats");
        long noDxt5 = mask("DXT1", "DXT3", "ETC2_RGB", "ETC2_RGBA");
        check(!RendererInfo.allSupported(noDxt5, dxt) && RendererInfo.textures(null, noDxt5, with, dxt).contains("Unsupported: DXT5")
            && RendererInfo.textures(null, noDxt5, with, dxt).contains("Supported: DXT1, DXT3, ETC2_RGB, ETC2_RGBA"), "a lacking format keeps the lists");
        check(!RendererInfo.allSupported(null, dxt) && RendererInfo.textures(null, null, with, dxt).contains("Support not checked"),
            "an unprobed renderer is not \"supported\"");
        check(!RendererInfo.allSupported(all, Collections.<String>emptyList())
            && RendererInfo.textures(null, all, Collections.<String>emptyList(), Collections.<String>emptyList()).contains("Source formats"),
            "unknown source formats are not \"supported\"");
        check(Texts.t(null, Texts.TEX_ALL_SUPPORTED).length() < 48, "short");

        /* What a conversion converts, and what the cache covers. */
        List<String> missing = Arrays.asList("DXT1", "DXT5");
        check(TextureFormats.uncovered(missing, 0, null).equals(missing), "no cache: everything missing");
        check(TextureFormats.uncovered(missing, TextureBackend.ETC2, null).isEmpty(), "a cache that covers all (a backend converting everything)");
        check(TextureFormats.uncovered(Arrays.asList("DXT1", "DXT5", "BC5"), TextureBackend.ETC2, Arrays.asList("DXT1", "DXT5")).equals(Arrays.asList("BC5")),
            "a selective cache: only the formats it does not cover");
        check(TextureFormats.uncovered(Arrays.asList("DXT1"), TextureBackend.ASTC, Arrays.asList("DXT1", "DXT5")).isEmpty(),
            "a selective cache that covers what is missing: nothing");
        check("*".equals(TextureFormats.covered(null, missing, true)) && "*".equals(TextureFormats.covered(Arrays.asList("DXT1"), null, true))
            && "*".equals(TextureFormats.covered(Collections.<String>emptyList(), missing, false)), "everything converted: all covered");
        check("DXT1,DXT5".equals(TextureFormats.covered(Collections.<String>emptyList(), missing, true))
            && "DXT1,DXT5,BC5".equals(TextureFormats.covered(missing, Arrays.asList("DXT5", "BC5"), true)), "a selective job adds its formats");
        check(TextureFormats.covers("*") == null && TextureFormats.covers("DXT1,BC5").equals(Arrays.asList("DXT1", "BC5"))
            && TextureFormats.covers("").isEmpty(), "the record read back");
        System.out.println(checks + " texture selection checks, " + failures + " failed");
        System.exit(failures == 0 ? 0 : 1);
    }
}
'''


OFFER = r'''
import java.util.*;
import java.io.File;
class Texts {
    static final int TEXTURES=98,NOT_NOW=138,TEX_OFFER=225,TEX_CONVERT_ONLY=245,TEX_CONVERT_ALL=246,CANCEL=23,OK=24,
        TEX_REQUIRED=249,TEX_UNREADABLE=250;
    static String t(Object c,int id){return "#"+id;}
    static String fmt(Object c,int id,Object... a){return "#"+id+Arrays.toString(a);}
}
class Spec {
    static class Mode {String id="vulkan-turnip";}
    static class Distribution {String id="game";boolean readsCache(Mode m){return true;}}
    List<String> etc2Formats=Arrays.asList("ETC2_RGB","ETC2_RGBA"),astcFormats=Arrays.asList("ASTC_4x4");
    boolean conversionRequired;
}
class TextureBackend {
    static final int ETC2=1,ASTC=2;
    boolean selective,astc=true;boolean selective(){return selective;}boolean canEncode(int f){return f==ETC2||astc;}
    static class Scan {long textures=10;int converted;String failure;List<String> convertedFormats;}
}
class State {
    static final String CHOICES="choices";static final Properties values=new Properties();
    static String get(Object c,String f,String k,String d){return values.getProperty(k,d);}
    static boolean put(Object c,String f,String k,String v){if(v==null)values.remove(k);else values.setProperty(k,v);return true;}
}
class Launch {static Long caps;static Long textureCaps(Object c,Spec.Mode m,Object gpu){return caps;}}
class Job {final int format;final List<String> sources;Job(int f,List<String> s){format=f;sources=s;}}
class Builder {
    interface Click {void onClick(Object dialog,int which);}
    String title,message;final Map<String,Runnable> buttons=new LinkedHashMap<>();
    Builder setTitle(String t){title=t;return this;}
    Builder setMessage(String m){message=m;return this;}
    Builder setPositiveButton(String l,Click c){buttons.put(l,()->{if(c!=null)c.onClick(null,-1);});return this;}
    Builder setNegativeButton(String l,Click c){buttons.put(l,()->{if(c!=null)c.onClick(null,-2);});return this;}
    Builder setNeutralButton(String l,Click c){buttons.put(l,()->{if(c!=null)c.onClick(null,-3);});return this;}
    void press(String l){Runnable r=buttons.get(l);if(r==null)throw new AssertionError(l+" not in "+buttons.keySet());r.run();}
}
class Ui {final List<Builder> shown=new ArrayList<>();Builder dialog(){return new Builder();}Object show(Builder b){shown.add(b);return b;}}
public class TextureOfferCheck {
    final Ui ui=new Ui();final Spec spec=new Spec();TextureBackend textures=new TextureBackend();TextureBackend.Scan textureScan=new TextureBackend.Scan();
    Object gpu=new Object();String textureSource="source";Spec.Distribution texturePlay;List<String> originals=Arrays.asList("DXT1","DXT5","BC5");
    final List<Job> jobs=new ArrayList<>();int starts;
    boolean idle(){return true;}Spec.Mode textureMode(){return new Spec.Mode();}TextureBackend textureBackend(){return textures;}
    String textureSourceKey(){return "source";}boolean ready(Spec.Distribution d){return true;}void refresh(int... s){}
    List<String> originalFormats(){return originals;}String rendererTitle(Spec.Mode m){return "Turnip";}
    boolean offerModTextures(Spec.Distribution d){return false;}boolean startEdition(Spec.Distribution d){++starts;return true;}
    File textureRoot(){return new File("game");}
    Job textureJob(TextureBackend b,File root,Object mods,int format,List<String> sources){return new Job(format,sources);}
    void confirmJob(Job job){jobs.add(job);}
''' + "%METHODS%" + r'''
    static long mask(String... names){long m=0;for(String n:names)m|=1L<<TextureFormats.index(n);return m;}
    static TextureOfferCheck start(boolean selective,int converted,String... caps){
        State.values.clear();TextureOfferCheck c=new TextureOfferCheck();c.textures.selective=selective;c.textureScan.converted=converted;
        Launch.caps=mask(caps);return c;
    }
    public static void main(String[] args){
        Spec.Distribution d=new Spec.Distribution();
        /* A backend that converts everything: as before, and the offer says so. */
        TextureOfferCheck c=start(false,0,"BC5","ETC2_RGB","ETC2_RGBA","ASTC_4x4");
        assert c.offerTextures(d)&&c.ui.shown.size()==1;
        Builder b=c.ui.shown.get(0);
        assert b.message.contains("#225[Turnip, DXT1, DXT5]")&&b.message.contains("#246[DXT1, DXT5, BC5]") : b.message;
        b.press("ETC2");assert c.jobs.size()==1&&c.jobs.get(0).format==1&&c.jobs.get(0).sources==null : "everything, no source list";
        assert c.textureSources()==null : "no sources for a backend that converts everything";
        c=start(false,1,"ETC2_RGB","ETC2_RGBA");
        assert !c.offerTextures(d) : "its cache covers every format";
        /* A selective backend: only what the renderer lacks. */
        c=start(true,0,"BC5","ETC2_RGB","ETC2_RGBA","ASTC_4x4");
        assert c.textureSources().equals(Arrays.asList("DXT1","DXT5"));
        assert c.offerTextures(d);b=c.ui.shown.get(0);
        assert b.message.contains("#225[Turnip, DXT1, DXT5]")&&b.message.contains("#245[DXT1, DXT5]")&&!b.message.contains("#246") : b.message;
        assert b.buttons.keySet().containsAll(Arrays.asList("ETC2","ASTC","#138"));
        b.press("ASTC");assert c.jobs.get(0).format==2&&c.jobs.get(0).sources.equals(Arrays.asList("DXT1","DXT5")) : "the lacking formats only";
        c=start(true,0,"BC5","ETC2_RGB","ETC2_RGBA","ASTC_4x4");c.textures.astc=false;c.offerTextures(d);
        assert !c.ui.shown.get(0).buttons.containsKey("ASTC") : "canEncode still decides the ASTC button";
        /* A renderer change: the cache (ETC2, DXT1 and DXT5) does not cover BC5. */
        c=start(true,1,"ETC2_RGB","ETC2_RGBA","ASTC_4x4");State.values.setProperty("textureCovers.source","DXT1,DXT5");
        assert c.cacheCovers().equals(Arrays.asList("DXT1","DXT5"))&&c.offerTextures(d);b=c.ui.shown.get(0);
        assert b.message.contains("#225[Turnip, BC5]")&&b.message.contains("#245[BC5]") : b.message;
        assert b.buttons.containsKey("ETC2")&&!b.buttons.containsKey("ASTC") : "the cache's own target format only";
        b.press("ETC2");assert c.jobs.get(0).format==1&&c.jobs.get(0).sources.equals(Arrays.asList("BC5"));
        c=start(true,2,"ETC2_RGB","ETC2_RGBA");State.values.setProperty("textureCovers.source","DXT1,DXT5");
        assert !c.offerTextures(d) : "an ASTC cache the renderer cannot read is not extended";
        c=start(true,1,"BC5","ETC2_RGB","ETC2_RGBA");State.values.setProperty("textureCovers.source","DXT1,DXT5");
        assert !c.offerTextures(d)&&c.textureSources()==null : "the cache covers everything this renderer lacks";
        c=start(true,1,"ETC2_RGB","ETC2_RGBA");c.textureScan.convertedFormats=Arrays.asList("DXT1","BC5");
        assert c.offerTextures(d)&&c.ui.shown.get(0).message.contains("#245[DXT5]") : "the backend's own word comes first";
        c=start(true,1,"ETC2_RGB","ETC2_RGBA");
        assert !c.offerTextures(d) : "a cache from before the record covers all";
        /* Not now is remembered for this renderer and these formats; another lack asks again. */
        c=start(true,0,"BC5","ETC2_RGB","ETC2_RGBA");c.offerTextures(d);c.ui.shown.get(0).press("#138");
        assert c.starts==1&&c.jobs.isEmpty()&&!c.offerTextures(d)&&c.ui.shown.size()==1;
        Launch.caps=mask("ETC2_RGB","ETC2_RGBA");assert c.offerTextures(d)&&c.ui.shown.size()==2 : "a renderer lacking more is asked";
        c=start(true,0,"DXT1","DXT5","BC5","ETC2_RGB");
        assert !c.offerTextures(d)&&c.textureSources()==null : "nothing missing: nothing offered";
        /* port.json textures.conversionRequired (owner, 24 Nov 2026): no "Not now", Cancel does not start and is not
           remembered, an earlier decline does not count, and a renderer the converter cannot serve is explained. */
        c=start(true,0,"BC5","ETC2_RGB","ETC2_RGBA","ASTC_4x4");c.spec.conversionRequired=true;
        assert c.offerTextures(d);b=c.ui.shown.get(0);
        assert !b.buttons.containsKey("#138")&&b.buttons.containsKey("#23")&&b.message.contains("#249[Turnip]") : b.buttons.keySet()+" "+b.message;
        b.press("#23");assert c.starts==0&&c.jobs.isEmpty() : "Cancel leaves the player in the launcher";
        assert c.offerTextures(d)&&c.ui.shown.size()==2 : "the next Play asks again";
        c.ui.shown.get(1).press("ASTC");assert c.jobs.size()==1&&c.starts==0&&c.jobs.get(0).sources.equals(Arrays.asList("DXT1","DXT5"));
        c=start(true,0,"BC5","ETC2_RGB","ETC2_RGBA");c.spec.conversionRequired=true;
        State.values.setProperty("textureOffer.source.vulkan-turnip.DXT1,DXT5","1");
        assert c.offerTextures(d)&&c.starts==0 : "a decline remembered before the flag does not skip a required conversion";
        c=start(true,0,"BC5");c.spec.conversionRequired=true;
        assert c.offerTextures(d)&&c.ui.shown.get(0).message.contains("#250[Turnip, DXT1, DXT5]")&&c.starts==0&&c.jobs.isEmpty()
            : "the converter makes nothing this renderer reads: explained, no start";
        c=start(true,0,"BC5");assert !c.offerTextures(d) : "without the flag: as before";
        System.out.println("PASS texture conversion by the selected renderer: a selective backend converts only the lacking formats and says which, a renderer change extends the cache by what it does not cover, a backend that converts everything says so and keeps its behaviour, declines remembered per renderer and formats");
    }
}
'''


def offer_checks(root, folder):
    source = (root / "android/src/port/launcher/LauncherActivity.java").read_text(encoding="utf-8")
    methods = "\n".join(shared.method(source, name) for name in (
        "private boolean offerTextures(", "private List<String> cacheCovers(",
        "private List<String> textureSources(", "private void startTextures(int format, List<String> sources)"))
    methods += "\n" + re.search(r"^    private String coverKey\(\) [^\n]+", source, re.M).group()
    methods = methods.replace("android.app.AlertDialog.Builder", "Builder")
    methods += "\n    void startTextures(int format){startTextures(format,null);}\n"
    formats = (root / "android/src/port/launcher/TextureFormats.java").read_text(encoding="utf-8")
    work = folder / "texture-offer"
    work.mkdir()
    path = work / "TextureOfferCheck.java"
    path.write_text(OFFER.replace("%METHODS%", methods) + "\n" + formats[formats.index("final class TextureFormats"):], encoding="utf-8")
    subprocess.run([shared.tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(work), str(path)], check=True)
    subprocess.run([shared.tool("java"), "-ea", "-cp", str(work), "TextureOfferCheck"], check=True)
    job = shared.method(source, "private Work.Job textureJob(TextureBackend backend, File root, List<TextureBackend.Mod> mods, int format, List<String> sources)")
    assert "backend.convert(root, cache, format," in job and "index, fd, only)" in job and "List<String> only = selective ? sources : null;" in job, \
        "sources reach only a selective backend"
    assert "TextureFormats.covered(before, sources, selective)" in job and "State.put(LauncherActivity.this, State.CHOICES, coverKey, null)" in job, \
        "a conversion records what it covers, removing it forgets"
    answer = shared.method(source, "private void answerStartOffer(")
    assert "textureJob(textures, textureRoot(), null, TextureBackend.ETC2, textureSources())" in answer, "the combined start offer converts selectively too"
    backend = (root / "android/src/port/launcher/TextureBackend.java").read_text(encoding="utf-8")
    assert "default boolean selective() { return false; }" in backend and "return convert(game, cache, format, threads, index, archiveFd);" in backend, \
        "backends that do not opt in keep converting everything"
    return True


def java_checks(root, folder):
    work = folder / "texture-selection-java"
    classes = work / "classes"
    classes.mkdir(parents=True)
    check = work / "TextureSelectionCheck.java"
    check.write_text(CHECK, encoding="utf-8")
    jar = shared.android_jar()
    sources = sorted((root / "android/src/port/launcher").glob("*.java")) + [check]
    subprocess.run([shared.tool("javac"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-cp", str(jar), "-d", str(classes),
                    *map(str, sources)], check=True)
    return subprocess.run([shared.tool("java"), "-Xmx128m", "-cp", os.pathsep.join([str(classes), str(jar)]),
                           "port.launcher.TextureSelectionCheck"]).returncode == 0


def spec_checks(root):
    """port.json textures.conversionRequired: a boolean, and only with a converter (textures.backend)."""
    sys.path.insert(0, str(root / "tools"))
    import launcher
    import json
    spec = json.loads((root / "examples/homm5.port.json").read_text(encoding="utf-8"))
    base = {k: v for k, v in (spec.get("textures") or {}).items() if k not in ("backend", "conversionRequired")}
    launcher.validate(dict(spec, textures=dict(base, backend="port.launcher.Backend", conversionRequired=True)))
    for textures, word in ((dict(base, backend="port.launcher.Backend", conversionRequired="yes"), "true or false"),
                           (dict(base, conversionRequired=True), "needs textures.backend")):
        try:
            launcher.validate(dict(spec, textures=textures))
            raise AssertionError("accepted textures " + repr(textures))
        except launcher.SpecError as failure:
            assert word in str(failure), failure
    print("PASS textures.conversionRequired: validated as a boolean that needs a converter")
    return True


def check(root, folder):
    ok = java_checks(root, folder)
    ok &= offer_checks(root, folder)
    ok &= spec_checks(root)
    return ok


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="launcher-texture-selection-") as temporary:
        sys.exit(0 if check(Path(__file__).resolve().parents[1], Path(temporary)) else 1)
