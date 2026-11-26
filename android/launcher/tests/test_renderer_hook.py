"""Game-specific renderer refusals must drive the same statuses as normal checks."""
from pathlib import Path
import subprocess
import tempfile
from test_group_ui import method


def check(root, folder):
    from run_tests import java_tool
    source = (root / "android/src/port/launcher/Renderers.java").read_text(encoding="utf-8")
    body = method(source, "static List<Status> evaluate(Context context, Spec spec, Spec.Distribution d, Gpu gpu, boolean convertedTextures, boolean originalsRemoved)")
    program = r'''
import java.util.*;
class Context {}
class Gpu {String renderer="Adreno 735",glesDriver="GL driver";}
class Spec {
    static class Mode {String id;boolean vulkanKind(){return !id.equals("gles");}String driverKey(){return id.equals("turnip")?"turnip":"stock";}List<String> originalFormats=new ArrayList<>();}
    static class Distribution {List<String> renderers=Arrays.asList("stock","turnip","gles");List<String> textureFormats=null,originalTextureRenderers=new ArrayList<>();}
    Mode mode(String id){Mode m=new Mode();m.id=id;return m;}
}
class Probe {
    static String FILE="probe";static Map<String,String> report;
    static boolean needed(Spec s){return true;}static Map<String,String> report(Context c){return report;}static boolean running(Context c){return false;}
}
class PortHooks {
    static final PortHooks instance=new PortHooks();String seenGpu,seenDriver;
    static PortHooks of(Context c){return instance;}
    String rendererProblem(Context c,String mode,String gpu,String driver){
        if(!mode.equals("stock"))return null;seenGpu=gpu;seenDriver=driver;
        return gpu.contains("Adreno")?"Choose Turnip":null;
    }
}
class RendererHookCheck {
    static class Status {Spec.Mode mode;boolean available,verified;String reason;
        Status(Spec.Mode m,boolean a,boolean v,String r){mode=m;available=a;verified=v;reason=r;}}
    static Set<String> libraries(Context c){return new HashSet<>(Arrays.asList(Probe.FILE));}
    static Status evaluate(Context c,Spec.Mode m,Gpu g,Set<String> p,boolean converted,boolean removed,boolean carried,
            Map<String,String> report,boolean probing,List<String> formats,boolean originals,Spec spec){return new Status(m,true,true,null);}
    /* PRODUCTION */
    public static void main(String[] args){
        Spec spec=new Spec();Spec.Distribution d=new Spec.Distribution();Gpu gpu=new Gpu();Context c=new Context();
        List<Status> status=evaluate(c,spec,d,gpu,false,false);
        assert !status.get(0).available&&!status.get(0).verified&&status.get(0).reason.equals("Choose Turnip");
        assert status.get(1).verified&&status.get(2).verified : "a refusal is limited to its renderer";
        assert PortHooks.instance.seenGpu.equals("Adreno 735")&&PortHooks.instance.seenDriver.equals("");
        Probe.report=new HashMap<>();Probe.report.put("stock.device","Mali-G715");Probe.report.put("stock.driver","vendor Vulkan");
        status=evaluate(c,spec,d,gpu,false,false);
        assert status.get(0).available : "the selected Vulkan driver's report has priority over GLES";
        assert PortHooks.instance.seenDriver.equals("vendor Vulkan");
        Probe.report.put("stock.device","Adreno 650");
        assert !evaluate(c,spec,d,gpu,false,false).get(0).available;
        System.out.println("renderer hook: refusal, driver identity, missing report and unrelated modes passed");
    }
}
'''.replace("/* PRODUCTION */", body)
    path = folder / "RendererHookCheck.java"
    path.write_text(program, encoding="utf-8")
    subprocess.run([java_tool("javac"), "--release", "8", "-Xlint:-options", "-d", str(folder), str(path)], check=True)
    subprocess.run([java_tool("java"), "-ea", "-cp", str(folder), "RendererHookCheck"], check=True)
    return True


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        check(Path(__file__).resolve().parents[1], Path(folder))
