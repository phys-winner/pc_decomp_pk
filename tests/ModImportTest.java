package org.painkiller.port.launcher;

import java.io.*;
import java.nio.*;
import java.nio.charset.*;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

public final class ModImportTest {
    static int checks;
    static void check(boolean value,String what) { if (!value) throw new AssertionError(what); checks++; }
    static final ModImport.Progress QUIET=new ModImport.Progress() {
        public void check() { }
        public void update(long done,long total,String file) { }
    };
    static Path zip(Path path,Charset charset,String... names) throws Exception {
        try (ZipOutputStream out=new ZipOutputStream(Files.newOutputStream(path),charset)) {
            for (String name:names) {
                out.putNextEntry(new ZipEntry(name)); out.write(("payload "+name).getBytes(StandardCharsets.UTF_8)); out.closeEntry();
            }
        }
        return path;
    }
    static String id(int n) { return String.format(Locale.ROOT,"%020d",n); }
    static ModImport.Result install(Path source,Path mods,int n) throws Exception {
        return ModImport.install(source.toFile(),mods.toFile(),id(n),QUIET);
    }
    static void refused(Path source,Path mods,int n,String message) throws Exception {
        try { install(source,mods,n); throw new AssertionError("accepted "+message); }
        catch (IOException expected) { checks++; }
        check(!Files.exists(mods.resolve(id(n))) && !Files.exists(mods.resolve(id(n)+".part")),"rollback "+message);
    }
    static void central(Path file,int flag,int disk,long size,long crc) throws Exception {
        byte[] raw=Files.readAllBytes(file); ByteBuffer b=ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN);
        for (int i=0;i<raw.length-46;i++) if (b.getInt(i)==0x02014b50) {
            if (flag>=0) b.putShort(i+8,(short)flag);
            if (size>=0) b.putInt(i+24,(int)size);
            if (crc>=0) b.putInt(i+16,(int)crc);
            break;
        }
        if (disk>=0) for (int i=0;i<=raw.length-22;i++) if (b.getInt(i)==0x06054b50) b.putShort(i+4,(short)disk);
        Files.write(file,raw);
    }
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-mod-import-"), mods=root.resolve("mods");
        try {
            Path archive=zip(root.resolve("Lost Alpha 2.0.zip"),StandardCharsets.UTF_8,
                "Outer/Inner/data/LScripts/Loader.lua","Outer/Inner/data/Maps/тест.txt",
                "Outer/Inner/Bin/Engine.dll","Outer/Inner/Bin/Painkiller.exe","Outer/Inner/Bin/mod.cfg",
                "Outer/Inner/Bin/other.dat","Outer/Inner/Data/run.PS1","Outer/Inner/Bin/sub/run.bat");
            ModImport.Result imported=install(archive,mods,1); Path mod=imported.folder.toPath();
            check(Files.isRegularFile(mod.resolve("Data/LScripts/Loader.lua")),"wrapped root");
            check(Files.isRegularFile(mod.resolve("Data/Maps/тест.txt")),"UTF8 names");
            check(imported.engineWarning,"different engine warning");
            check(!Files.exists(mod.resolve("Bin/Engine.dll")) && !Files.exists(mod.resolve("Bin/Painkiller.exe")),"engine skipped");
            check(!Files.exists(mod.resolve("Bin/other.dat")) && Files.exists(mod.resolve("Bin/mod.cfg")),"Bin allowlist");
            check(!Files.exists(mod.resolve("Data/run.PS1")),"scripts that execute OS commands skipped");
            String json=new String(Files.readAllBytes(mod.resolve("mod.json")),StandardCharsets.UTF_8);
            check(json.contains("\"title\":\"Lost Alpha 2.0\"") && json.contains("\"engineWarning\":true"),"metadata");
            check(json.contains("\"executables\":{") && json.contains("\"Engine.dll\":")
                && json.contains("\"Painkiller.exe\":"),"discarded executable hashes recorded");
            archive=zip(root.resolve("content.zip"),StandardCharsets.UTF_8,"Wrapped/LScripts/Loader.lua","Wrapped/Maps/level.dat","Wrapped/new.pkm");
            mod=install(archive,mods,2).folder.toPath();
            check(Files.exists(mod.resolve("Data/LScripts/Loader.lua")) && Files.exists(mod.resolve("Data/new.pkm")),"only Data content root");
            for (String path:new String[]{"../escape","/absolute","C:/drive","outer/../escape","Data\\escape","Data//double","Data/file. "}) {
                archive=zip(root.resolve("bad.zip"),StandardCharsets.UTF_8,"Data/Maps/good",path);
                refused(archive,mods,3,path);
            }
            archive=zip(root.resolve("duplicates.zip"),StandardCharsets.UTF_8,"Data/Maps/level","data/maps/LEVEL");
            refused(archive,mods,4,"case-insensitive duplicate");
            archive=zip(root.resolve("collision.zip"),StandardCharsets.UTF_8,"Data/Maps","Data/Maps/level");
            refused(archive,mods,4,"file-directory collision");
            archive=zip(root.resolve("case.zip"),StandardCharsets.UTF_8,"data/lscripts/a.lua","Data/LScripts/b.lua");
            mod=install(archive,mods,5).folder.toPath();
            check(Files.exists(mod.resolve("Data/lscripts/a.lua")) && Files.exists(mod.resolve("Data/lscripts/b.lua")),"directory case merged");
            Path folder=Files.createDirectories(root.resolve("folder/wrapper/Data/Textures"));
            Files.write(folder.resolve("new.txt"),new byte[]{1,2,3});
            mod=install(root.resolve("folder"),mods,6).folder.toPath();
            check(Arrays.equals(Files.readAllBytes(mod.resolve("Data/Textures/new.txt")),new byte[]{1,2,3}),"folder import");
            check(Files.exists(folder.resolve("new.txt")),"folder source preserved");
            Path cancel=Files.createDirectories(root.resolve("cancel/Data/Maps"));
            Files.write(cancel.resolve("large"),new byte[200000]);
            final boolean[] stop={false};
            try {
                ModImport.install(root.resolve("cancel").toFile(),mods.toFile(),id(7),new ModImport.Progress() {
                    public void check() throws IOException { if (stop[0]) throw new IOException("cancel"); }
                    public void update(long done,long total,String file) { stop[0]=true; }
                });
                throw new AssertionError("cancel ignored");
            } catch (IOException expected) { checks++; }
            check(!Files.exists(mods.resolve(id(7))) && !Files.exists(mods.resolve(id(7)+".part")),"cancel leaves nothing");
            archive=zip(root.resolve("cancel.zip"),StandardCharsets.UTF_8,"Data/Maps/a");
            stop[0]=false;
            try {
                ModImport.install(archive.toFile(),mods.toFile(),id(7),new ModImport.Progress() {
                    public void check() throws IOException { if (stop[0]) throw new IOException("cancel"); }
                    public void update(long done,long total,String file) { stop[0]=true; }
                });
                throw new AssertionError("ZIP cancel ignored");
            } catch (IOException expected) { checks++; }
            check(!Files.exists(mods.resolve(id(7))) && !Files.exists(mods.resolve(id(7)+".part")),"ZIP cancel leaves nothing");
            for (Charset charset:new Charset[]{Charset.forName("IBM866"),Charset.forName("windows-1251")}) {
                archive=zip(root.resolve("codepage.zip"),charset,"Data/Maps/Моды.txt");
                int n=charset.name().contains("866") ? 8 : 9;
                mod=install(archive,mods,n).folder.toPath();
                check(Files.exists(mod.resolve("Data/Maps/Моды.txt")),charset.name()+" name decoded");
            }
            for (byte[] signature:new byte[][]{{'7','z',(byte)0xbc,(byte)0xaf,0x27,0x1c},{'R','a','r','!',0x1a,7}}) {
                Path input=root.resolve("unsupported.zip"); Files.write(input,signature);
                try { install(input,mods,10); throw new AssertionError("unsupported signature"); }
                catch (IOException e) { check(e.getMessage().contains("file manager"),"unpack guidance"); }
            }
            archive=zip(root.resolve("encrypted.zip"),StandardCharsets.UTF_8,"Data/Maps/a");
            central(archive,1,-1,-1,-1); refused(archive,mods,11,"encrypted");
            archive=zip(root.resolve("split.zip"),StandardCharsets.UTF_8,"Data/Maps/a");
            central(archive,-1,1,-1,-1); refused(archive,mods,11,"split");
            archive=zip(root.resolve("crc.zip"),StandardCharsets.UTF_8,"Data/Maps/a");
            central(archive,-1,-1,-1,0); refused(archive,mods,11,"CRC mismatch");
            archive=zip(root.resolve("full.zip"),StandardCharsets.UTF_8,"Data/Maps/a");
            // ZIP64 sentinel isn't needed: 4 GiB suffices to exceed a small test volume on some hosts.
            central(archive,-1,-1,0xfffffff0L,-1); refused(archive,mods,11,"declared length or space");
            archive=zip(root.resolve("stock-engine.zip"),StandardCharsets.UTF_8,"Bin/Engine.dll","Data/Maps/a");
            central(archive,-1,-1,4440064L,0xA0EB95B2L);
            refused(archive,mods,12,"forged reference CRC and length do not establish executable identity");
            try (ZipOutputStream out=new ZipOutputStream(Files.newOutputStream(archive))) {
                out.putNextEntry(new ZipEntry("Bin/Engine.dll"));
                Files.copy(Paths.get("original/bin/Engine.dll"),out); out.closeEntry();
                out.putNextEntry(new ZipEntry("Data/Maps/a")); out.write(1); out.closeEntry();
            }
            check(!install(archive,mods,12).engineWarning,"actual reference executable accepted");
            archive=zip(root.resolve("content-with-bin.zip"),StandardCharsets.UTF_8,"LScripts/Loader.lua","Bin/Engine.dll","Bin/config.ini");
            imported=install(archive,mods,13);
            check(imported.engineWarning && new File(imported.folder,"Bin/config.ini").isFile(),"Data-content root retains safe Bin and engine warning");
            // Device fixture: lowercase scripts, a new map PAK, legacy readme and inert engine.
            archive=zip(root.resolve("Lost Alpha Test.zip"),Charset.forName("windows-1251"),
                "Lost Alpha Test 2.0/data/lscripts/hud/menu/mainmenublack.lua",
                "Lost Alpha Test 2.0/Data/Maps1.pak", "Lost Alpha Test 2.0/Bin/Прочти-notes.txt",
                "Lost Alpha Test 2.0/Bin/Engine.dll");
            imported=install(archive,mods,14); mod=imported.folder.toPath();
            check(imported.engineWarning && !Files.exists(mod.resolve("Bin/Engine.dll")),"device fixture engine skipped and reported");
            check(Files.isRegularFile(mod.resolve("Data/lscripts/hud/menu/mainmenublack.lua"))
                && Files.isRegularFile(mod.resolve("Data/Maps1.pak"))
                && Files.isRegularFile(mod.resolve("Bin/Прочти-notes.txt")),"device fixture mixed case and CP1251 readme preserved");
            archive=zip(root.resolve("Not a mod.zip"),StandardCharsets.UTF_8,"random.txt");
            try { install(archive,mods,15); throw new AssertionError("random ZIP accepted"); }
            catch (IOException e) {
                check("No Data or game content found".equals(Failure.of(e).detail),"non-mod reason survives Work failure wrapping for translation");
            }
            Path stage=Files.createDirectories(mods.resolve(id(16)+".part/Data/Maps"));
            Files.write(stage.resolve("partial.bin"),new byte[]{1,2,3});
            Path unrelated=Files.createDirectories(mods.resolve("player-files.part"));
            check(ModImport.cleanupStaging(mods.toFile(),()->true)==0 && Files.exists(stage),"active work prevents staging cleanup");
            check(ModImport.cleanupStaging(mods.toFile(),()->false)==1 && !Files.exists(mods.resolve(id(16)+".part")),"interrupted import reclaimed");
            check(Files.isRegularFile(mod.resolve("Data/Maps1.pak")) && Files.exists(unrelated),"published payload and unrelated folder preserved");
            ModImport.delete(unrelated.toFile());
            Path retiring=Files.createDirectories(mods.resolve(id(17)));
            Files.write(retiring.resolve("mod.json"),"{}".getBytes(StandardCharsets.UTF_8));
            Files.write(retiring.resolve("payload"),new byte[]{1,2,3});
            File retired=ModImport.retire(retiring.toFile());
            check(!Files.exists(retiring) && new File(retired,"mod.json").isFile(),"retired mod is unavailable before any payload deletion");
            // Simulate process death/I/O failure at this boundary: published name stays absent.
            check(retired.getName().equals(id(17)+".part") && !Files.exists(mods.resolve(id(17))),"failed deletion cannot leave a selectable partial mod");
            check(ModImport.cleanupStaging(mods.toFile(),()->false)==1 && !retired.exists(),"cleanup reclaims interrupted retirement");
            try (java.util.stream.Stream<Path> paths=Files.list(mods)) {
                check(paths.noneMatch(p->p.getFileName().toString().endsWith(".part")),"no staging folders remain");
            }
            System.out.println("PASS mod import: "+checks+" checks");
        } finally { ModImport.delete(root.toFile()); }
    }
}
