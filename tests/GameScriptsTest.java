package org.painkiller.port;

import java.io.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

public final class GameScriptsTest {
    static int checks;
    static void check(boolean yes, String message) { checks++; if (!yes) throw new AssertionError(message); }
    static byte[] text(String s) { return s.getBytes(StandardCharsets.UTF_8); }
    static void u32(OutputStream out, long value) throws IOException {
        for (int i=0;i<4;i++) out.write((int)(value >> (8*i)) & 255);
    }
    static byte[] pak(Map<String,byte[]> entries, boolean compressed) throws Exception {
        ByteArrayOutputStream data=new ByteArrayOutputStream(), index=new ByteArrayOutputStream();
        u32(index,entries.size()); int i=0;
        for (Map.Entry<String,byte[]> e:entries.entrySet()) {
            byte[] name=e.getKey().getBytes(StandardCharsets.ISO_8859_1), raw=e.getValue(), stored=raw;
            if (compressed) {
                ByteArrayOutputStream z=new ByteArrayOutputStream();
                try (DeflaterOutputStream d=new DeflaterOutputStream(z)) { d.write(raw); }
                stored=z.toByteArray();
            }
            u32(index,name.length);
            for (int k=0;k<name.length;k++) index.write(name[k] ^ ((i+name.length%5+2*(k+name.length))&255));
            u32(index,5+data.size()); u32(index,raw.length); u32(index,stored.length);
            data.write(stored); i++;
        }
        ByteArrayOutputStream out=new ByteArrayOutputStream(); out.write(compressed?1:0);
        u32(out,5+data.size()); out.write(data.toByteArray()); out.write(index.toByteArray()); return out.toByteArray();
    }
    static Map<String,byte[]> entries(String... pairs) {
        Map<String,byte[]> m=new LinkedHashMap<>();
        for (int i=0;i<pairs.length;i+=2) m.put(pairs[i],text(pairs[i+1])); return m;
    }
    static byte[] manifest(Map<String,byte[]> m) {
        StringBuilder s=new StringBuilder();
        for (Map.Entry<String,byte[]> e:m.entrySet()) {
            CRC32 c=new CRC32(); c.update(e.getValue());
            s.append(Long.toHexString(c.getValue())).append(' ').append(e.getValue().length).append(" lscripts/")
                .append(e.getKey().toLowerCase(Locale.ROOT)).append('\n');
        }
        return text(s.toString());
    }
    static GameScripts inspect(File folder,byte[] stock) throws IOException {
        return GameScripts.inspect(folder,new ByteArrayInputStream(stock));
    }
    static void bad(File root,File file,byte[] bytes,byte[] stock,String message) throws Exception {
        Files.write(file.toPath(),bytes);
        try { inspect(root,stock); throw new AssertionError(message); }
        catch (IOException expected) { checks++; }
    }
    static void synthetic() throws Exception {
        Path temp=Files.createTempDirectory("pk-game-scripts-");
        try {
            File root=temp.toFile(), data=new File(root,"dAtA"); check(data.mkdir(),"data");
            File file=new File(data,"lScRiPtS.PaK");
            Map<String,byte[]> base=entries("Loader.lua","loader","Main/Cfg.lua","cfg","Main/Lang_English.txt","text","Main/attack.state","state");
            byte[] stock=manifest(base), valid=pak(base,true); Files.write(file.toPath(),valid);
            check(!inspect(root,stock).modded,"stock");
            base.put("Main/Cfg.lua",text("new")); Files.write(file.toPath(),pak(base,true));
            GameScripts r=inspect(root,stock);
            check(r.modded && !r.modLoader && r.changed.size()==1,"code");
            check(r.conflicts(new HashSet<>(Arrays.asList("DATA/LSCRIPTS/Main/CFG.lua"))),"conflict case");
            check(!r.conflicts(Collections.singleton("lscripts/main/other.lua")),"small mod keeps layer");
            Files.write(file.toPath(),valid);
            File loose=new File(data,"LSCRIPTS/Main/CFG.LUA"); check(loose.getParentFile().mkdirs(),"loose");
            Files.write(loose.toPath(),text("cfg")); check(!inspect(root,stock).modded,"stock loose");
            Files.write(loose.toPath(),text("override")); check(inspect(root,stock).changed.size()==1,"loose wins");
            Files.delete(loose.toPath());
            base.put("Main/Cfg.lua",text("cfg")); base.put("Main/Lang_English.txt",text("translation"));
            base.put("local.lua",text("local")); base.put("Editor/foo.lua",text("editor"));
            Files.write(file.toPath(),pak(base,false)); check(!inspect(data,stock).modded,"texts leftovers ignored");
            base.put("Loader.lua",text("mod loader")); base.put("Main/extra.lua",text("extra"));
            Files.write(file.toPath(),pak(base,true)); r=inspect(root,stock);
            check(r.modLoader && r.changed.size()==2,"loader and additional");
            check(r.conflicts(Collections.emptySet()),"loader conflicts always");
            Files.write(file.toPath(),valid);
            File other=new File(data,"Addon.pak");
            Files.write(other.toPath(),pak(entries("LScripts/Main/extra.lua","extra"),true));
            check(inspect(root,stock).changed.contains("lscripts/main/extra.lua"),"other pack namespace");
            Files.delete(other.toPath());
            byte[] broken=valid.clone(); Arrays.fill(broken,1,5,(byte)255); bad(root,file,broken,stock,"directory");
            bad(root,file,Arrays.copyOf(valid,valid.length-1),stock,"truncated index");
            broken=valid.clone(); int dir=ByteBuffer.wrap(broken,1,4).order(ByteOrder.LITTLE_ENDIAN).getInt();
            ByteBuffer.wrap(broken).order(ByteOrder.LITTLE_ENDIAN).putInt(dir,0x7fffffff); bad(root,file,broken,stock,"count");
            broken=valid.clone(); int record=dir+4+4+"Loader.lua".length();
            ByteBuffer.wrap(broken).order(ByteOrder.LITTLE_ENDIAN).putInt(record+4,17*1024*1024); bad(root,file,broken,stock,"huge size");
            broken=valid.clone(); ByteBuffer.wrap(broken).order(ByteOrder.LITTLE_ENDIAN).putInt(record+8,dir); bad(root,file,broken,stock,"truncated entry");
            broken=valid.clone(); broken[5]=0; bad(root,file,broken,stock,"bad compressed stream");
            // Compressed payload expands beyond its otherwise plausible declared size.
            broken=pak(entries("Loader.lua",new String(new char[100000]).replace('\0','x')),true);
            dir=ByteBuffer.wrap(broken,1,4).order(ByteOrder.LITTLE_ENDIAN).getInt();
            record=dir+4+4+"Loader.lua".length();
            ByteBuffer.wrap(broken).order(ByteOrder.LITTLE_ENDIAN).putInt(record+4,6);
            bad(root,file,broken,stock,"false output size bomb");
            // Every declaration is within the entry cap, but the accumulated size exceeds 256 MiB.
            Map<String,byte[]> many=new LinkedHashMap<>();
            for (int i=0;i<17;i++) many.put("extra"+i+".lua",text("x"));
            broken=pak(many,true);
            dir=ByteBuffer.wrap(broken,1,4).order(ByteOrder.LITTLE_ENDIAN).getInt();
            ByteBuffer view=ByteBuffer.wrap(broken).order(ByteOrder.LITTLE_ENDIAN);
            int cursor=dir+4;
            for (int i=0;i<17;i++) {
                int n=view.getInt(cursor); cursor+=4+n;
                view.putInt(cursor+4,16*1024*1024); cursor+=12;
            }
            bad(root,file,broken,stock,"total output limit");
            Files.write(file.toPath(),valid);
            File cache=new File(root,"verdict.cache");
            check(!GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,1).modded,"cold cache");
            check(!GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,1).modded,"warm cache");
            Files.write(loose.toPath(),text("override"));
            check(GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,1).modded,"loose invalidates cache");
            Files.delete(loose.toPath());
            check(!GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,2).modded,"build invalidates cache");
            base.put("Loader.lua",text("changed cache loader"));
            Files.write(file.toPath(),pak(base,true));
            r=GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,2);
            check(r.modLoader,"pak invalidates cache");
            check(r.modLoader == GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,2).modLoader,"cached loader exact");
            Files.write(cache.toPath(),text("broken"));
            check(GameScripts.inspectCached(root,new ByteArrayInputStream(stock),cache,2).modded,"broken cache rebuilt");
            System.out.println("PASS GameScripts " + checks + " checks");
        } finally {
            try (java.util.stream.Stream<Path> paths=Files.walk(temp)) {
                for (Path p:(Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(p);
            }
        }
    }
    public static void main(String[] args) throws Exception {
        if (args.length==0) { synthetic(); return; }
        for (int i=1;i<args.length;i++) {
            long start=System.nanoTime(); GameScripts result;
            try (InputStream manifest=new FileInputStream(args[0])) { result=GameScripts.inspect(new File(args[i]),manifest); }
            double ms=(System.nanoTime()-start)/1000000.0;
            File cache=new File(args[0]+".cache");
            try (InputStream manifest=new FileInputStream(args[0])) { GameScripts.inspectCached(new File(args[i]),manifest,cache,1); }
            long cachedStart=System.nanoTime();
            GameScripts cached;
            try (InputStream manifest=new FileInputStream(args[0])) { cached=GameScripts.inspectCached(new File(args[i]),manifest,cache,1); }
            check(cached.changed.equals(result.changed) && cached.modLoader == result.modLoader,"cached real verdict");
            System.out.printf(Locale.ROOT,"cached %.3f ms%n",(System.nanoTime()-cachedStart)/1000000.0);

            System.out.printf(Locale.ROOT,"%s: modded=%s changed=%d modLoader=%s %.3f ms%n",args[i],result.modded,result.changed.size(),result.modLoader,ms);
            Files.write(Paths.get(args[0]+".changed"),result.changed,StandardCharsets.UTF_8);
        }
    }
}
