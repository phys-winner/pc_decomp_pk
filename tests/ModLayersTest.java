package org.painkiller.port;

import java.io.*;
import java.nio.file.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

public final class ModLayersTest {
    static GameScripts inspect(Path base,Path mod,byte[] stock) throws Exception {
        return GameScripts.inspectEffective(base.toFile(),mod.toFile(),new ByteArrayInputStream(stock));
    }
    static void mounted(Path root,Path mod,byte[] stock,byte[] pak) throws Exception {
        Path archive=root.resolve("archive.zip"), index=root.resolve("mount.zmi"), sidecar=Files.createDirectory(root.resolve("sidecar"));
        byte[] raw=new byte[pak.length+40]; System.arraycopy(pak,0,raw,17,pak.length); Files.write(archive,raw);
        byte[] name="Data/LScripts.pak".getBytes(StandardCharsets.UTF_8);
        ByteBuffer b=ByteBuffer.allocate(48+34+name.length).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(0x31494d5a).putInt(1).putLong(raw.length).position(48);
        b.putLong(17).putLong(pak.length).putInt(0).putInt(0).putLong(0).putShort((short)name.length).put(name);
        Files.write(index,b.array());
        Files.write(mod.resolve("LScripts.pak"),GameScriptsTest.pak(GameScriptsTest.entries("Loader.lua","mounted custom"),true));
        GameScripts result=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),mod.getParent().toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(result.modLoader && result.changed.contains("lscripts/main/stock.lua"),"mounted base whole-pak replacement");
        Files.delete(mod.resolve("LScripts.pak"));
        Files.write(mod.resolve("extra.pkm"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","mounted pkm"),true));
        result=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),mod.getParent().toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(result.modLoader,"mounted base plus mod PKM");
        Path loose=Files.createDirectories(mod.resolve("lscripts")).resolve("Loader.lua");
        Files.write(loose,GameScriptsTest.text("stock"));
        result=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.toFile(),mod.getParent().toFile(),new ByteArrayInputStream(stock));
        GameScriptsTest.check(!result.modded,"mounted base plus mod loose override of PKM");
    }
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-mod-layers-");
        try {
            Path base=Files.createDirectories(root.resolve("base/Data"));
            Path mod=Files.createDirectories(root.resolve("mod/Data"));
            Map<String,byte[]> entries=GameScriptsTest.entries("Loader.lua","stock","Main/Stock.lua","base");
            byte[] stock=GameScriptsTest.manifest(entries);
            Files.write(base.resolve("LScripts.pak"),GameScriptsTest.pak(entries,true));
            GameScriptsTest.check(!inspect(base.getParent(),mod.getParent(),stock).modded,"empty mod keeps stock scripts");
            Files.write(mod.resolve("LScripts.pak"),GameScriptsTest.pak(GameScriptsTest.entries("Loader.lua","custom"),true));
            GameScripts result=inspect(base.getParent(),mod.getParent(),stock);
            GameScriptsTest.check(result.modLoader,"mod whole pak replaces base loader");
            GameScriptsTest.check(result.changed.contains("lscripts/main/stock.lua"),"replacement pak does not inherit missing base members");
            Files.delete(mod.resolve("LScripts.pak"));
            Files.write(mod.resolve("addon.pkm"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","pkm"),true));
            GameScriptsTest.check(inspect(base.getParent(),mod.getParent(),stock).modLoader,"PKM effective loader");
            Path loose=Files.createDirectories(base.resolve("LScripts")).resolve("Loader.lua");
            Files.write(loose,GameScriptsTest.text("stock"));
            GameScriptsTest.check(!inspect(base.getParent(),mod.getParent(),stock).modded,"base loose overrides mod PKM");
            Files.write(Files.createDirectories(mod.resolve("lscripts")).resolve("LOADER.LUA"),GameScriptsTest.text("loose mod"));
            GameScriptsTest.check(inspect(base.getParent(),mod.getParent(),stock).modLoader,"mod loose overrides base loose");
            Files.delete(mod.resolve("lscripts/LOADER.LUA")); Files.delete(loose); Files.delete(mod.resolve("addon.pkm"));
            Files.write(mod.resolve("unused.pak"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","inert"),true));
            GameScriptsTest.check(!inspect(base.getParent(),mod.getParent(),stock).modded,"unregistered new PAK remains inert");
            Files.write(base.resolve("same.pkm"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","base pkm"),true));
            Files.write(mod.resolve("SAME.PKM"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","stock"),true));
            GameScriptsTest.check(!inspect(base.getParent(),mod.getParent(),stock).modded,"case-insensitive whole PKM shadow");
            Files.write(mod.resolve("z-last.pkm"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","last"),true));
            GameScriptsTest.check(inspect(base.getParent(),mod.getParent(),stock).modLoader,"sorted last PKM wins");
            Files.delete(mod.resolve("SAME.PKM")); Files.delete(mod.resolve("z-last.pkm"));
            mounted(root,mod,stock,Files.readAllBytes(base.resolve("LScripts.pak")));
            System.out.println("PASS effective mod layers: "+GameScriptsTest.checks+" checks");
        } finally {
            try (java.util.stream.Stream<Path> paths=Files.walk(root)) {
                for (Path p:(Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(p);
            }
        }
    }
}
