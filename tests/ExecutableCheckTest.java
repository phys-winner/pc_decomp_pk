package org.painkiller.port;

import java.io.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.nio.file.attribute.FileTime;
import java.util.*;

public final class ExecutableCheckTest {
    static int checks;
    static void check(boolean value,String what) { if (!value) throw new AssertionError(what); checks++; }
    static String hash(Path file) throws IOException {
        try (InputStream in=Files.newInputStream(file)) { return ExecutableCheck.sha256(in); }
    }
    static ExecutableCheck.Result run(Path game,Path mod,Map<String,String> record,ExecutableCheck.Cache cache,boolean hidden) {
        return ExecutableCheck.check(game.toFile(),mod==null ? null : mod.toFile(),"Test mod",record,cache,hidden);
    }
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-executable-check-"),game=root.resolve("game"),bin=Files.createDirectories(game.resolve("Bin"));
        try {
            for (String name:ExecutableCheck.NAMES) Files.copy(Paths.get("original/bin",name),bin.resolve(name));
            ExecutableCheck.Cache cache=new ExecutableCheck.Cache(root.resolve("cache").toFile());
            ExecutableCheck.Result result=run(game,null,null,cache,false);
            check(!result.showDialog() && result.verdict().equals("reference"),"reference pair");
            check(cache.reads==2 && cache.hits==0,"first check reads two files");
            cache.save(); cache=new ExecutableCheck.Cache(root.resolve("cache").toFile());
            result=run(game,null,null,cache,false);
            check(!result.showDialog() && cache.reads==0 && cache.hits==2,"persistent cache survives process restart");
            Path exe=bin.resolve("Painkiller.exe"); byte[] bytes=Files.readAllBytes(exe); bytes[bytes.length-1]^=1;
            Files.write(exe,bytes); Files.setLastModifiedTime(exe,FileTime.fromMillis(System.currentTimeMillis()+5000));
            result=run(game,null,null,cache,false);
            check(result.showDialog() && result.unsupported.size()==1 && result.unsupported.get(0).name.equals("Painkiller.exe"),"same-size modified EXE invalidates mtime cache");
            check(result.unsupported.get(0).mod==null,"base game scope");
            result=run(game,null,null,cache,true);
            check(result.showDialog(),"legacy global flag cannot suppress a finding");
            Set<String> accepted=new HashSet<>(); accepted.add(result.unsupported.get(0).key()); result.accept(accepted);
            check(!result.showDialog() && result.verdict().contains("suppressed"),"exact acknowledged key suppresses identical finding");
            ExecutableCheck.Cache broken=new ExecutableCheck.Cache(null) {
                @Override String hash(File source,long offset,long size) throws IOException { throw new IOException("injected read failure"); }
            };
            ExecutableCheck.Result unreadable=run(game,null,null,broken,false);
            check(unreadable.unreadable==2 && !unreadable.showDialog() && !unreadable.hasUnsupportedBase()
                && unreadable.unsupported.isEmpty() && unreadable.errors.size()==2,"hash IO failure is not a finding or an override");
            Path engine=bin.resolve("Engine.dll"); Files.write(engine,new byte[]{1,2,3});
            result=run(game,null,null,cache,false);
            check(result.showDialog() && result.unsupported.size()==2,"both modified named");
            result.accept(accepted);
            check(result.pending().size()==1 && result.pending().get(0).name.equals("Engine.dll"),"new binary is not hidden by accepted EXE");
            bytes[bytes.length-2]^=1; Files.write(exe,bytes);
            Files.setLastModifiedTime(exe,FileTime.fromMillis(System.currentTimeMillis()+10000));
            result=run(game,null,null,cache,false); result.accept(accepted);
            check(result.pending().size()==2,"same name with a new hash needs new acknowledgement");
            Files.delete(exe); Files.delete(engine);
            result=run(game,null,null,cache,false);
            check(!result.showDialog() && result.missing==2 && result.verdict().equals("missing"),"missing is not unsupported");
            for (String name:ExecutableCheck.NAMES) Files.copy(Paths.get("original/bin",name),bin.resolve(name));
            Path mod=Files.createDirectories(root.resolve("mod"));
            Map<String,String> record=new HashMap<>();
            record.put("Engine.dll",hash(Paths.get("original/bin/Engine.dll")));
            result=run(game,mod,record,cache,false);
            check(!result.showDialog() && !result.oldMod,"reference mod record");
            record.put("Engine.dll",hash(root.resolve("cache")));
            result=run(game,mod,record,cache,false);
            check(result.showDialog() && result.unsupported.size()==1 && result.unsupported.get(0).mod.equals("Test mod"),"discarded modified mod executable named");
            String modKey=result.unsupported.get(0).key();
            check(modKey.startsWith("v1|mod:mod|Engine.dll|"),"mod acceptance scope uses stable folder id, not display title");
            result.accept(Collections.singleton(modKey)); check(!result.showDialog(),"accepted mod record hidden");
            Path secondMod=Files.createDirectories(root.resolve("other-mod"));
            result=run(game,secondMod,record,cache,false); result.accept(Collections.singleton(modKey));
            check(result.showDialog(),"different mod id cannot reuse an acceptance");
            result=run(game,mod,record,cache,false); result.accept(Collections.singleton("v1|base|Engine.dll|"+record.get("Engine.dll")));
            check(result.showDialog(),"base acceptance cannot hide a mod finding");
            check(result.unsupported.get(0).hash.equals(record.get("Engine.dll")),"mod hash retained");
            result=run(game,mod,null,cache,false);
            check(!result.showDialog() && result.oldMod,"old mod without record makes no claim");
            Files.createDirectories(mod.resolve("bIN")); Files.write(mod.resolve("bIN/eNGINE.DLL"),new byte[]{7});
            result=run(game,mod,null,cache,false);
            check(result.showDialog() && result.unsupported.size()==1,"actual mod Bin file found ignoring case");
            result=run(game,mod,record,cache,false);
            check(result.unsupported.size()==2,"distinct recorded and hand-copied hashes remain distinct findings");
            result.accept(Collections.singleton(modKey));
            check(result.showDialog() && result.pending().size()==1,"accepted discarded hash cannot hide a new hand-copied mod binary");
            record.put("Engine.dll",hash(mod.resolve("bIN/eNGINE.DLL")));
            result=run(game,mod,record,cache,false);
            check(result.unsupported.size()==1,"identical recorded and retained hashes deduplicated");
            // Stored-archive launch: one binary in a bounded archive region, one in the sidecar.
            byte[] original=Files.readAllBytes(Paths.get("original/bin/Engine.dll"));
            Path archive=root.resolve("stored.zip"); Files.write(archive,original);
            Path sidecar=Files.createDirectories(root.resolve("sidecar/Bin"));
            Files.copy(exe,sidecar.resolve("Painkiller.exe"));
            ByteBuffer index=ByteBuffer.allocate(512).order(ByteOrder.LITTLE_ENDIAN);
            index.putInt(0x31494d5a).putInt(2).putLong(original.length); index.position(48);
            for (String name:ExecutableCheck.NAMES) {
                byte[] path=("Bin/"+name).getBytes(StandardCharsets.UTF_8); boolean side=name.endsWith("exe");
                index.putLong(0).putLong(side ? Files.size(exe) : original.length).putInt(0).putInt(side ? 1 : 0).putLong(0).putShort((short)path.length).put(path);
            }
            Path inventory=root.resolve("index"); Files.write(inventory,Arrays.copyOf(index.array(),index.position()));
            result=ExecutableCheck.checkMounted(inventory.toFile(),archive.toFile(),sidecar.getParent().toFile(),null,null,null,cache,false);
            check(!result.showDialog() && result.verdict().equals("reference"),"stored archive and sidecar references");
            original[10]^=1; Files.write(archive,original);
            Files.setLastModifiedTime(archive,FileTime.fromMillis(System.currentTimeMillis()+5000));
            result=ExecutableCheck.checkMounted(inventory.toFile(),archive.toFile(),sidecar.getParent().toFile(),null,null,null,cache,false);
            check(result.showDialog() && result.unsupported.get(0).name.equals("Engine.dll"),"stored archive modified executable");
            System.out.println("PASS executable check: "+checks+" checks");
        } finally {
            try (java.util.stream.Stream<Path> paths=Files.walk(root)) {
                for (Path path:(Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
            }
        }
    }
}
