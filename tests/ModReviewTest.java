package org.painkiller.port;

import java.io.*;
import java.nio.file.*;
import java.util.*;

public final class ModReviewTest {
    static void u64(OutputStream out, long value) throws IOException {
        GameScriptsTest.u32(out,value); GameScriptsTest.u32(out,value >>> 32);
    }
    static void mountIndex(Path index, long length, String[] names, long[][] regions) throws IOException {
        try (OutputStream out=Files.newOutputStream(index)) {
            out.write(GameScriptsTest.text("ZMI1")); GameScriptsTest.u32(out,names.length); u64(out,length);
            out.write(new byte[32]);
            for (int i=0;i<names.length;i++) {
                u64(out,regions[i][0]); u64(out,regions[i][1]);
                GameScriptsTest.u32(out,0); GameScriptsTest.u32(out,regions[i][2]); u64(out,0);
                byte[] name=GameScriptsTest.text(names[i]); out.write(name.length); out.write(name.length >>> 8); out.write(name);
            }
        }
    }
    static void mounted(Path root, byte[] stock, byte[] pak) throws Exception {
        Path archive=root.resolve("archive.zip"), index=root.resolve("mount.zmi");
        Path sidecar=Files.createDirectory(root.resolve("sidecar"));
        byte[] raw=new byte[pak.length+48]; System.arraycopy(pak,0,raw,17,pak.length);
        Files.write(archive,raw);
        mountIndex(index,raw.length,new String[]{"Data/LScripts.pak"},new long[][]{{17,pak.length,0}});
        GameScripts r=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(!r.modded,"mounted stored stock");
        // A compressed ZIP entry lives in the sidecar, while loose script bytes stay in the archive.
        Path data=Files.createDirectory(sidecar.resolve("Data"));
        Files.write(data.resolve("LScripts.pak"),pak);
        byte[] mod=GameScriptsTest.text("mod loader"); Files.write(archive,mod);
        mountIndex(index,mod.length,new String[]{"Data/LScripts.pak","Data/LScripts/Loader.lua"},
                   new long[][]{{0,pak.length,1},{0,mod.length,0}});
        r=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(r.modLoader && r.conflicts(Collections.emptySet()),"mounted mod loader");
        Files.write(data.resolve("broken.pak"), GameScriptsTest.text("broken"));
        r=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(r.modLoader,"mounted broken unrelated pak retains loader");
        Path loose=Files.createDirectories(data.resolve("LScripts/Templates")).resolve("new.CActor");
        Files.write(loose,GameScriptsTest.text("loose"));
        r=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(r.changed.contains("lscripts/templates/new.cactor"),"mounted loose addition");
        for (long[] bad : new long[][]{{0,mod.length+1,0},{0,mod.length,2},{-1,mod.length,0}}) {
            mountIndex(index,mod.length,new String[]{"Data/LScripts.pak"},new long[][]{bad});
            try {
                GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),new ByteArrayInputStream(stock));
                throw new AssertionError("bad mount region accepted");
            } catch (IOException expected) { GameScriptsTest.checks++; }
        }
        // Valid archive, but the PAK region ends before its directory. No reads may escape it.
        Files.write(archive,raw);
        mountIndex(index,raw.length,new String[]{"Data/LScripts.pak"},new long[][]{{17,9,0}});
        Files.delete(data.resolve("LScripts.pak"));
        try {
            GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),new ByteArrayInputStream(stock));
            throw new AssertionError("PAK read escaped mount region");
        } catch (IOException expected) { GameScriptsTest.checks++; }
    }

    public static void main(String[] args) throws Exception {
        Path root = Files.createTempDirectory("pk-mod-review-");
        try {
            Path data = Files.createDirectory(root.resolve("Data"));
            Map<String,byte[]> base = GameScriptsTest.entries("Loader.lua", "stock");
            byte[] manifest = GameScriptsTest.manifest(base);
            Path pak = data.resolve("LScripts.pak");
            Files.write(pak, GameScriptsTest.pak(base, true));
            Path loose = Files.createDirectories(data.resolve("LScripts/Templates"));
            for (String name : Arrays.asList("new.CActor", "new.state", "notes.txt", "noextension")) {
                Path extra = loose.resolve(name);
                Files.write(extra, GameScriptsTest.text("extra"));
                GameScripts result = GameScriptsTest.inspect(root.toFile(), manifest);
                String p = "lscripts/templates/" + name.toLowerCase(Locale.ROOT);
                GameScriptsTest.check(result.changed.equals(Collections.singletonList(p)), "additional " + name);
                GameScriptsTest.check(result.conflicts(Collections.singleton("Data/" + p)), "conflict " + name);
                GameScriptsTest.check(!result.conflicts(Collections.singleton("Data/LScripts/other.lua")), "unrelated " + name);
                Files.delete(extra);
                base.put("Templates/" + name, GameScriptsTest.text("packed"));
                Files.write(pak, GameScriptsTest.pak(base, true));
                result = GameScriptsTest.inspect(root.toFile(), manifest);
                GameScriptsTest.check(result.changed.contains(p), "packed additional " + name);
                base.remove("Templates/" + name);
                Files.write(pak, GameScriptsTest.pak(base, true));
            }
            for (String name : Arrays.asList("a.bak", "a.tmp", "a~", "a.editor", "vssver.scc", "Lang_German.txt", "credits.txt"))
                Files.write(loose.resolve(name), GameScriptsTest.text("ignored"));
            GameScriptsTest.check(!GameScriptsTest.inspect(root.toFile(), manifest).modded, "ignore list unchanged");
            Files.write(data.resolve("broken.pak"), GameScriptsTest.text("broken"));
            GameScriptsTest.check(!GameScriptsTest.inspect(root.toFile(), manifest).modded,"broken unrelated pak retains stock");
            Files.write(data.resolve("LScripts/Loader.lua"), GameScriptsTest.text("mod loader"));
            GameScriptsTest.check(GameScriptsTest.inspect(root.toFile(), manifest).modLoader,"broken unrelated pak retains loader");
            Files.delete(data.resolve("LScripts/Loader.lua"));
            Files.delete(data.resolve("broken.pak"));
            mounted(root,manifest,GameScriptsTest.pak(base,true));
            System.out.println("PASS additional LScripts formats and mounted installations: " + GameScriptsTest.checks + " checks");
        } finally {
            try (java.util.stream.Stream<Path> paths = Files.walk(root)) {
                for (Path p : (Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(p);
            }
        }
    }
}
