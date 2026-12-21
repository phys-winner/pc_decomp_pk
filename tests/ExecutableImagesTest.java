package org.painkiller.port;

import java.io.*;
import java.nio.*;
import java.nio.file.*;
import java.nio.file.attribute.FileTime;
import java.util.*;

public final class ExecutableImagesTest {
    static int checks;
    static void check(boolean value,String what) { if (!value) throw new AssertionError(what); checks++; }
    static ExecutableCheck.Result inspect(Path game) {
        return ExecutableCheck.check(game.toFile(),null,null,null,new ExecutableCheck.Cache(null),false);
    }
    static File prepare(Path game,File images) throws IOException {
        return ExecutableImages.prepare(game.toFile(),images,null,null,null,inspect(game));
    }
    static int u16(byte[] bytes,int at) { return ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).getShort(at)&65535; }
    static int u32(byte[] bytes,int at) { return ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).getInt(at); }
    static int raw(byte[] bytes,int rva) {
        int pe=u32(bytes,0x3c), count=u16(bytes,pe+6), table=pe+24+u16(bytes,pe+20);
        for (int i=0;i<count;i++) {
            int s=table+40*i, va=u32(bytes,s+12), size=u32(bytes,s+16);
            if (rva>=va && rva-va<size) return u32(bytes,s+20)+rva-va;
        }
        throw new AssertionError("RVA not file-backed");
    }
    static int dataByte(String name) { return name.equals("Engine.dll") ? 0x3e8fff : 0x8ffff; }
    static void refused(Path game,File images,boolean layout,String what) throws Exception {
        try { prepare(game,images); throw new AssertionError("accepted "+what); }
        catch (ExecutableImages.LayoutException e) { check(layout && e.files.contains("Engine.dll"),what); }
        catch (IOException e) { check(!layout,what); }
    }
    public static void main(String[] args) throws Exception {
        Path root=Files.createTempDirectory("pk-executable-images-"),game=root.resolve("game"),bin=Files.createDirectories(game.resolve("Bin"));
        try {
            File images=root.resolve("images").toFile();
            for (String name:ExecutableCheck.NAMES) {
                byte[] original=Files.readAllBytes(Paths.get("original/bin",name));
                Files.write(bin.resolve(name),original);
                ExecutableLayout.Spec spec=ExecutableLayout.spec(name);
                check(ExecutableCheck.sha256(new ByteArrayInputStream(original)).equals(spec.sourceHash),"layout constant tied to reference SHA "+name);
                check(ExecutableLayout.compatible(name,original),"reference layout "+name);
                byte[] changed=original.clone(); changed[dataByte(name)]^=1;
                check(ExecutableLayout.compatible(name,changed),"scalar DATA change allowed "+name);
                int pe=u32(original,0x3c), table=pe+24+u16(original,pe+20);
                int[] protectedOffsets={pe+0x34,pe+0x50,table+8,table+12,table+36,pe+24+96+8,pe+24+96+12*8,
                    raw(original,u32(original,pe+24+96+8)),raw(original,u32(original,pe+24+96+12*8)),0x1000};
                for (int at:protectedOffsets) {
                    changed=original.clone(); changed[at]^=1;
                    check(!ExecutableLayout.compatible(name,changed),"required header/section/import/IAT/code bytes pinned "+name+" at "+at);
                }
                changed=original.clone(); changed[name.equals("Engine.dll") ? 0x3e6004 : 0x8f3c4]^=1;
                check(!ExecutableLayout.compatible(name,changed),"initial DATA pointer or delayed IAT is pinned "+name);
            }
            Files.createDirectories(images.toPath().resolve("old"));
            check(prepare(game,images)==null && images.list().length==0,"reference start writes no overrides and prunes old folders");
            Path engine=bin.resolve("Engine.dll"),exe=bin.resolve("Painkiller.exe");
            byte[] engineBytes=Files.readAllBytes(engine); engineBytes[dataByte("Engine.dll")]^=1; Files.write(engine,engineBytes);
            File first=prepare(game,images);
            check(new File(first,"Engine.dll").isFile() && first.list().length==1,"only non-reference Engine is prepared");
            check(Arrays.equals(engineBytes,Files.readAllBytes(new File(first,"Engine.dll").toPath())),"DATA change retained, not replaced with a reference image");
            check(Arrays.equals(engineBytes,Files.readAllBytes(engine)),"base file not rewritten");
            Files.write(bin.resolve("mss32.dll"),new byte[]{7});
            check(prepare(game,images).equals(first) && !new File(first,"mss32.dll").exists(),"auxiliary module never prepared, even if modified");
            Files.setLastModifiedTime(engine,FileTime.fromMillis(System.currentTimeMillis()+5000));
            check(prepare(game,images).equals(first),"identical bytes with a new mtime reuse one cache key");
            byte[] exeBytes=Files.readAllBytes(exe); exeBytes[dataByte("Painkiller.exe")]^=1; Files.write(exe,exeBytes);
            File second=prepare(game,images);
            check(!second.equals(first) && !first.exists() && images.list().length==1,"new key prunes every old folder");
            check(second.list().length==2 && new File(second,"Painkiller.exe").isFile(),"both and only non-reference allowed modules prepared");
            ExecutableCheck.Cache broken=new ExecutableCheck.Cache(null) {
                @Override String hash(File source,long offset,long size) throws IOException {
                    if (source.getName().equals("Engine.dll")) throw new IOException("injected IO error");
                    return super.hash(source,offset,size);
                }
            };
            ExecutableCheck.Result unknown=ExecutableCheck.check(game.toFile(),null,null,null,broken,false);
            check(unknown.unreadable==1 && unknown.unsupported.size()==1
                && ExecutableImages.prepare(game.toFile(),images,null,null,null,unknown)==null && images.list().length==0,
                "one unreadable binary prevents every prepared override; native strict path decides");
            second=prepare(game,images);
            long stale=ExecutableImages.begin(),current=ExecutableImages.begin();
            ExecutableCheck.Result checked=inspect(game);
            ExecutableImages.prepare(game.toFile(),images,null,null,null,checked,current);
            try { ExecutableImages.prepare(game.toFile(),images,null,null,null,checked,stale); throw new AssertionError("stale preparation accepted"); }
            catch (IOException expected) { check(second.isDirectory(),"stale preparation cannot prune the current folder"); }
            byte[] bad=engineBytes.clone(); bad[u32(bad,0x3c)+0x50]^=1; Files.write(engine,bad);
            refused(game,images,true,"different layout refused");
            check(images.list().length==0,"failed preparation leaves no old executable folder");
            Files.write(engine,engineBytes);
            Path blocked=root.resolve("not-a-directory"); Files.write(blocked,new byte[]{9});
            refused(game,blocked.toFile(),false,"cache IO/no-space-style failure is propagated");
            checked=inspect(game); Files.delete(engine);
            try { ExecutableImages.prepare(game.toFile(),images,null,null,null,checked); throw new AssertionError("missing candidate accepted"); }
            catch (IOException expected) { checks++; }
            for (String name:ExecutableCheck.NAMES) Files.copy(Paths.get("original/bin",name),bin.resolve(name),StandardCopyOption.REPLACE_EXISTING);
            check(prepare(game,images)==null && images.list().length==0,"restored reference data has no prepared images");
            System.out.println("PASS executable images/layout: "+checks+" checks");
        } finally {
            try (java.util.stream.Stream<Path> paths=Files.walk(root)) {
                for (Path path:(Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
            }
        }
    }
}
