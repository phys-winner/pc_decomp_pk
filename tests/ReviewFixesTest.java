package org.painkiller.port;

import java.io.*;
import java.nio.*;
import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

public final class ReviewFixesTest {
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-review-fixes-");
        try {
            Path game=Files.createDirectories(root.resolve("game/Data"));
            Map<String,byte[]> entries=GameScriptsTest.entries("Loader.lua","custom loader");
            byte[] stock=GameScriptsTest.manifest(GameScriptsTest.entries("Loader.lua","stock loader"));
            byte[] pak=GameScriptsTest.pak(entries,true);
            Files.write(game.resolve("LScripts.pak"),pak);
            Files.write(game.resolve("broken.pkm"),new byte[0]);
            GameScripts checked=GameScripts.inspect(game.getParent().toFile(),new ByteArrayInputStream(stock));
            GameScriptsTest.check(checked.modLoader,"base custom loader survives broken PKM");
            Files.write(game.resolve("valid.pkm"),GameScriptsTest.pak(GameScriptsTest.entries("LScripts/Loader.lua","stock loader"),true));
            checked=GameScripts.inspectCached(game.getParent().toFile(),new ByteArrayInputStream(stock),root.resolve("scripts.cache").toFile(),1);
            GameScriptsTest.check(checked.modLoader,"base ignores PKM exactly as 1.0.2");
            Path index=root.resolve("mount.zmi"), archive=root.resolve("archive.zip"), sidecar=Files.createDirectories(root.resolve("sidecar/Data"));
            Files.write(archive,pak);
            byte[] name="Data/LScripts.pak".getBytes(StandardCharsets.UTF_8);
            ByteBuffer b=ByteBuffer.allocate(48+34+name.length).order(ByteOrder.LITTLE_ENDIAN);
            b.putInt(0x31494d5a).putInt(1).putLong(pak.length).position(48);
            b.putLong(0).putLong(pak.length).putInt(0).putInt(0).putLong(0).putShort((short)name.length).put(name);
            Files.write(index,b.array()); Files.write(sidecar.resolve("broken.pkm"),new byte[0]);
            checked=GameScripts.inspectMounted(index.toFile(),archive.toFile(),sidecar.getParent().toFile(),new ByteArrayInputStream(stock));
            GameScriptsTest.check(checked.modLoader,"mounted base ignores broken PKM");
            Path bin=Files.createDirectories(game.getParent().resolve("Bin"));
            Path mod=Files.createDirectories(root.resolve("mod/Bin"));
            Path userdata=root.resolve("userdata");
            byte[] base="base config".getBytes(StandardCharsets.UTF_8), supplied="mod config".getBytes(StandardCharsets.UTF_8);
            Files.write(bin.resolve("config.ini"),base); Files.write(mod.resolve("config.ini"),supplied);
            ModConfig.prepare(game.getParent().toFile(),mod.getParent().toFile(),userdata.toFile());
            Path target=userdata.resolve("overlay/Bin/config.ini");
            GameScriptsTest.check(Arrays.equals(Files.readAllBytes(target),supplied),"effective mod config materialized");
            GameScriptsTest.check(Arrays.equals(Files.readAllBytes(bin.resolve("config.ini")),base) && Arrays.equals(Files.readAllBytes(mod.resolve("config.ini")),supplied),"lower configs unchanged");
            Files.write(mod.resolve("config.ini"),new byte[(int)ModConfig.LIMIT+1]);
            ModConfig.prepare(game.getParent().toFile(),mod.getParent().toFile(),userdata.toFile());
            GameScriptsTest.check(Arrays.equals(Files.readAllBytes(target),supplied),"existing profile config preserved");
            Files.delete(target);
            try { ModConfig.prepare(game.getParent().toFile(),mod.getParent().toFile(),userdata.toFile()); throw new AssertionError("oversized config accepted"); }
            catch (IOException expected) { GameScriptsTest.check(!Files.exists(target),"oversize leaves no partial config"); }
            Files.write(mod.resolve("config.ini"),supplied);
            ModConfig.prepare(game.getParent().toFile(),mod.getParent().toFile(),userdata.toFile());
            try (java.util.stream.Stream<Path> files=Files.list(target.getParent())) {
                GameScriptsTest.check(files.count()==1,"atomic copy leaves no staging files");
            }
            Files.delete(target); Files.delete(mod.resolve("config.ini"));
            ModConfig.prepare(game.getParent().toFile(),mod.getParent().toFile(),userdata.toFile());
            GameScriptsTest.check(Arrays.equals(Files.readAllBytes(target),base),"base installation config seeds effective defaults");
            System.out.println("PASS review scripts/config: "+GameScriptsTest.checks+" checks");
        } finally {
            try (java.util.stream.Stream<Path> files=Files.walk(root)) {
                for (Path p:(Iterable<Path>)files.sorted(Comparator.reverseOrder())::iterator) Files.delete(p);
            }
        }
    }
}
