package org.painkiller.port.launcher;

import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

public final class ReviewImportTest {
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-review-import-");
        try {
            Path mods=root.resolve("mods");
            Path source=Files.createDirectories(root.resolve("LooseMod/LScripts"));
            Files.write(source.resolve("Loader.lua"),new byte[]{1});
            Path nested=Files.createDirectories(source.getParent().resolve("Maps/level/Data"));
            Files.write(nested.resolve("map.txt"),new byte[]{2});
            ModImport.Result result=ModImport.install(source.getParent().toFile(),mods.toFile(),ModImportTest.id(31),ModImportTest.QUIET);
            ModImportTest.check(new java.io.File(result.folder,"Data/LScripts/Loader.lua").isFile(),"coherent loose root wins over nested Data");
            ModImportTest.check(new java.io.File(result.folder,"Data/Maps/level/Data/map.txt").isFile(),"nested map file preserved");
            Path zip=ModImportTest.zip(root.resolve("nested.zip"),StandardCharsets.UTF_8,"Wrap/LScripts/Loader.lua","Wrap/Maps/level/Data/map.txt","Wrap/Music/song.ogg");
            result=ModImport.install(zip.toFile(),mods.toFile(),ModImportTest.id(32),ModImportTest.QUIET);
            ModImportTest.check(new java.io.File(result.folder,"Data/Music/song.ogg").isFile(),"archive coherent root includes Music");
            zip=ModImportTest.zip(root.resolve("ambiguous.zip"),StandardCharsets.UTF_8,"B/Maps/b.txt","A/Maps/a.txt");
            result=ModImport.install(zip.toFile(),mods.toFile(),ModImportTest.id(33),ModImportTest.QUIET);
            ModImportTest.check(new java.io.File(result.folder,"Data/Maps/a.txt").isFile() && !new java.io.File(result.folder,"Data/Maps/b.txt").exists(),"ambiguous roots use lexical deterministic rule");
            String id=ModImportTest.id(31);
            ModProfiles.keep(root.toFile(),id,"LooseMod","LooseMod.zip");
            Path save=Files.createDirectories(root.resolve("mod_"+id+"/SaveGames")).resolve("save.dat");
            Files.write(save,new byte[]{9});
            ModImport.delete(mods.resolve(id).toFile());
            ModImportTest.check(ModProfiles.find(root.toFile(),"LooseMod").equals(Arrays.asList(id)),"folder reimport reconnects kept archive profile");
            ModImportTest.check(ModProfiles.find(root.toFile(),"LooseMod.zip").equals(Arrays.asList(id)),"same source reconnects profile");
            result=ModImport.install(source.getParent().toFile(),mods.toFile(),id,ModImportTest.QUIET);
            ModImportTest.check(Files.readAllBytes(save)[0]==9,"reimport preserves old save");
            ModImportTest.check(ModProfiles.find(root.toFile(),"LooseMod.zip").isEmpty(),"installed profile excluded from reassociation");
            ModImportTest.check(ModProfiles.find(root.toFile(),"Other.zip").isEmpty(),"unrelated profile excluded");
            System.out.println("PASS review roots/profiles: "+ModImportTest.checks+" checks");
        } finally { ModImport.delete(root.toFile()); }
    }
}
