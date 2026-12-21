package org.painkiller.port;

import java.io.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;

/** Prepare only layout-compatible, non-reference base Engine.dll/Painkiller.exe.
 * Auxiliary modules always take the native reference size/CRC path, never this cache. */
final class ExecutableImages {
    private static final java.util.logging.Logger LOG=java.util.logging.Logger.getLogger("painkiller");
    private static final String[] PATHS={"Bin/Engine.dll","Bin/Painkiller.exe"};
    private static final java.util.concurrent.atomic.AtomicLong REQUEST=new java.util.concurrent.atomic.AtomicLong();
    static long begin() { return REQUEST.incrementAndGet(); }
    static final class LayoutException extends IOException {
        final List<String> files;
        LayoutException(List<String> files) { super("Incompatible reference layout: "+files); this.files=files; }
    }
    private static final long LIMIT=64L<<20;
    private static final class Source {
        final File file; final long offset,size;
        Source(File file,long offset,long size) { this.file=file; this.offset=offset; this.size=size; }
        String stamp(int base) throws IOException {
            return file.getCanonicalPath()+":"+file.length()+":"+file.lastModified()+":"+offset+":"+size+":"+base;
        }
        byte[] read() throws IOException {
            if (size<0 || size>LIMIT || offset<0 || offset>file.length() || size>file.length()-offset)
                throw new IOException("Invalid PE image size");
            byte[] bytes=new byte[(int)size];
            try (RandomAccessFile in=new RandomAccessFile(file,"r")) { in.seek(offset); in.readFully(bytes); }
            return bytes;
        }
    }
    private static File child(File folder,String path) {
        File at=folder;
        for (String part:path.split("/")) {
            File next=new File(at,part);
            if (!next.exists()) {
                File[] children=at.listFiles();
                if (children!=null) for (File f:children) if (f.getName().equalsIgnoreCase(part)) { next=f; break; }
            }
            at=next;
        }
        return at;
    }
    private static Map<String,Source> sources(File game,String mount,String fd,String sidecar) throws IOException {
        Map<String,Source> result=new HashMap<>();
        if (mount==null || mount.isEmpty()) {
            for (String path:PATHS) {
                File file=child(game,path);
                if (file.isFile()) result.put(path.toLowerCase(Locale.ROOT),new Source(file,0,file.length()));
            }
            return result;
        }
        File index=new File(mount), archive=new File("/proc/self/fd/"+fd), loose=new File(sidecar);
        if (index.length()<48 || index.length()>32*1024*1024) throw new IOException("Invalid PE mount index");
        ByteBuffer b=ByteBuffer.wrap(Files.readAllBytes(index.toPath())).order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt()!=0x31494d5a) throw new IOException("Invalid PE mount magic");
        long count=b.getInt() & 0xffffffffL;
        if (b.getLong()!=archive.length() || count>200000 || count>(index.length()-48)/34) throw new IOException("Invalid PE mount inventory");
        b.position(48);
        for (long i=0;i<count;i++) {
            if (b.remaining()<34) throw new IOException("Truncated PE mount record");
            long offset=b.getLong(), size=b.getLong(); b.getInt(); int flags=b.getInt(); b.getLong();
            int n=b.getShort() & 65535;
            if (n==0 || n>b.remaining()) throw new IOException("Invalid PE mount name");
            byte[] raw=new byte[n]; b.get(raw); String path=new String(raw,StandardCharsets.UTF_8).replace('\\','/');
            for (String wanted:PATHS) if (path.equalsIgnoreCase(wanted)) {
                if ((flags & ~1)!=0) throw new IOException("Invalid PE mount flags");
                File file=flags==1 ? new File(loose,path) : archive;
                if (flags==1 && !file.getCanonicalPath().startsWith(loose.getCanonicalPath()+File.separator)) throw new IOException("Invalid PE sidecar path");
                if (result.put(wanted.toLowerCase(Locale.ROOT),new Source(file,flags==1 ? 0 : offset,size))!=null)
                    throw new IOException("Duplicate PE mount path");
            }
        }
        if (b.hasRemaining()) throw new IOException("Trailing PE mount record");
        return result;
    }
    private static void remove(File file) throws IOException {
        if (!Files.isSymbolicLink(file.toPath()) && file.isDirectory()) {
            File[] files=file.listFiles();
            if (files==null) throw new IOException("Cannot list executable cache");
            for (File child:files) remove(child);
        }
        Files.deleteIfExists(file.toPath());
    }
    private static void prune(File root,File keep) throws IOException {
        if (Files.isSymbolicLink(root.toPath())) throw new IOException("Invalid executable cache root");
        File[] files=root.listFiles();
        if (files==null) { if (root.exists()) throw new IOException("Cannot list executable cache"); return; }
        for (File file:files) if (!file.equals(keep)) remove(file);
    }
    private static void cleanUnused(File root) {
        try { prune(root,null); }
        catch (IOException | RuntimeException e) { LOG.warning("[port] exe check: unused image cache cleanup: "+e); }
    }
    static File prepare(File game,File root,String mount,String fd,String sidecar,ExecutableCheck.Result checked) throws IOException {
        return prepare(game,root,mount,fd,sidecar,checked,begin());
    }
    static synchronized File prepare(File game,File root,String mount,String fd,String sidecar,
                                     ExecutableCheck.Result checked,long request) throws IOException {
        if (request!=REQUEST.get()) throw new IOException("Superseded executable preparation");
        try { return prepareCurrent(game,root,mount,fd,sidecar,checked,request); }
        catch (IOException | RuntimeException e) {
            if (request==REQUEST.get()) try { prune(root,null); } catch (IOException | RuntimeException cleanup) { e.addSuppressed(cleanup); }
            throw e;
        }
    }
    private static File prepareCurrent(File game,File root,String mount,String fd,String sidecar,
                                       ExecutableCheck.Result checked,long request) throws IOException {
        if (checked.baseUnreadable>0 || checked.baseHashes.isEmpty()) { cleanUnused(root); return null; }
        Map<String,Source> sources=sources(game,mount,fd,sidecar);
        Map<String,byte[]> inputs=new LinkedHashMap<>(); List<String> incompatible=new ArrayList<>();
        StringBuilder identity=new StringBuilder("partial-layout-v2\n");
        // Always verify the two base observations, including cached references. Size/mtime can be preserved
        // by a file restore, so the digest used for the warning must come from these actual input bytes.
        for (String name:ExecutableCheck.NAMES) if (checked.baseHashes.containsKey(name)) {
            Source source=sources.get(("Bin/"+name).toLowerCase(Locale.ROOT));
            if (source==null) throw new IOException("Missing executable: "+name);
            String before=source.stamp(0);
            byte[] bytes=source.read();
            String hash=ExecutableCheck.sha256(new ByteArrayInputStream(bytes));
            if (!before.equals(source.stamp(0)))
                throw new IOException("Executable changed during preparation: "+name);
            if (!hash.equals(checked.baseHashes.get(name))) {
                if (checked.cache!=null) {
                    checked.cache.invalidate(source.file,source.offset,source.size);
                    try { checked.cache.save(); }
                    catch (IOException | RuntimeException e) { LOG.warning("[port] exe check: digest cache save: "+e); }
                }
                checked.refreshBase(name,hash);
                LOG.info("[port] exe check: refreshed stale digest for "+name+"; "+checked.verdict());
            }
            if (ExecutableCheck.reference(name,hash)) continue;
            ExecutableLayout.Spec layout=ExecutableLayout.spec(name);
            if (layout==null || source.size!=layout.size) { incompatible.add(name); continue; }
            if (!ExecutableLayout.compatible(name,bytes)) incompatible.add(name);
            inputs.put(name,bytes);
            identity.append(name).append('=').append(hash).append(':').append(layout.layoutHash).append('\n');
        }
        if (request!=REQUEST.get()) throw new IOException("Superseded executable preparation");
        if (!checked.hasUnsupportedBase()) { cleanUnused(root); return null; }
        if (!incompatible.isEmpty()) throw new LayoutException(incompatible);
        if (Files.isSymbolicLink(root.toPath())) throw new IOException("Invalid executable cache root");
        String key=ExecutableCheck.sha256(new ByteArrayInputStream(identity.toString().getBytes(StandardCharsets.UTF_8)));
        File target=new File(root,key);
        Files.createDirectories(target.toPath());
        for (Map.Entry<String,byte[]> input:inputs.entrySet()) {
            if (request!=REQUEST.get()) throw new IOException("Superseded executable preparation");
            String name=input.getKey(); File destination=new File(target,name);
            File stage=new File(target,name+".part");
            try (FileOutputStream out=new FileOutputStream(stage)) { out.write(input.getValue()); out.getFD().sync(); }
            Files.move(stage.toPath(),destination.toPath(),StandardCopyOption.REPLACE_EXISTING);
        }
        if (request!=REQUEST.get()) throw new IOException("Superseded executable preparation");
        prune(root,target);
        return target;
    }
}
