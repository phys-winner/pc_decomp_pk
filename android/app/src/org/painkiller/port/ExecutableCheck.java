package org.painkiller.port;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.util.*;

/** Identity of the PE inputs, not executable code loaded by Android. Plain Java for host tests. */
public final class ExecutableCheck {
    public static final String[] NAMES = {"Engine.dll", "Painkiller.exe"};
    // config/modules.json -> original/bin; the single supported Black Edition 1.64 input pair.
    private static final String[] REFERENCES = {
        "100aea0ae0f22e4e9ec745d0f4c6ea6d02061ebe296ee2e7b4eab84b67f93c52",
        "04847e193c96120edf55e4735c29c52401918ae6c327443788e9667d86d7da97"
    };
    public static boolean reference(String name, String hash) {
        for (int i=0; i<NAMES.length; i++) if (NAMES[i].equalsIgnoreCase(name)) return REFERENCES[i].equals(hash);
        return false;
    }
    public static String sha256(InputStream in) throws IOException {
        MessageDigest digest;
        try { digest=MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException e) { throw new AssertionError(e); }
        byte[] buffer=new byte[65536];
        for (int n; (n=in.read(buffer))!=-1;) digest.update(buffer,0,n);
        StringBuilder out=new StringBuilder(64);
        for (byte b:digest.digest()) out.append(String.format(Locale.ROOT,"%02x",b & 255));
        return out.toString();
    }
    public static final class Finding {
        public final String name, mod, hash, scope;
        Finding(String name,String mod,String hash,String scope) { this.name=name; this.mod=mod; this.hash=hash; this.scope=scope; }
        public String key() { return "v1|"+scope+"|"+name+"|"+hash; }
    }
    public static final class Result {
        public final List<Finding> unsupported=new ArrayList<>();
        public final List<String> errors=new ArrayList<>();
        private Set<String> accepted=Collections.emptySet();
        // Keep base observations even for references: preparation verifies both directions of a stale cache hit.
        final Map<String,String> baseHashes=new LinkedHashMap<>();
        Cache cache;
        public int missing, unreadable;
        int baseUnreadable;
        public boolean oldMod, suppressed;
        public void accept(Set<String> keys) {
            accepted=new HashSet<>(keys);
            suppressed=!unsupported.isEmpty() && pending().isEmpty();
        }
        public List<Finding> pending() {
            List<Finding> out=new ArrayList<>();
            for (Finding finding:unsupported) if (!accepted.contains(finding.key())) out.add(finding);
            return out;
        }
        public boolean showDialog() { return !pending().isEmpty(); }
        void refreshBase(String name,String hash) {
            unsupported.removeIf(finding -> finding.scope.equals("base") && finding.name.equals(name));
            digest(this,name,null,"base",hash);
            suppressed=!unsupported.isEmpty() && pending().isEmpty();
        }
        public boolean hasUnsupportedBase() {
            if (baseUnreadable>0) return false; // mod binaries are never used as prepared images
            for (Finding finding:unsupported) if (finding.mod==null) return true;
            return false;
        }
        public String verdict() {
            String verdict=!unsupported.isEmpty() ? "unsupported" : unreadable>0 ? "unverified" : missing>0 ? "missing" : "reference";
            return verdict+(suppressed ? " (suppressed)" : "")+(oldMod ? "; mod import history unknown" : "");
        }
    }
    /** A bounded persistent digest cache. A new APK still compares cached hashes with its references. */
    public static class Cache {
        private final File file;
        private final Properties values=new Properties();
        private boolean dirty;
        public int hits, reads;
        public Cache(File file) {
            this.file=file;
            if (file!=null && file.isFile() && file.length()<=131072) try (InputStream in=new FileInputStream(file)) {
                values.load(in);
            } catch (IOException | IllegalArgumentException ignored) { values.clear(); }
        }
        void invalidate(File source,long offset,long size) throws IOException {
            if (values.remove(source.getCanonicalPath()+"\n"+offset+":"+size)!=null) dirty=true;
        }
        String hash(File source,long offset,long size) throws IOException {
            long length=source.length(), time=source.lastModified();
            String key=source.getCanonicalPath()+"\n"+offset+":"+size;
            String stamp=length+":"+time+":";
            String saved=values.getProperty(key,"");
            if (saved.startsWith(stamp) && saved.substring(stamp.length()).matches("[0-9a-f]{64}")) {
                hits++; return saved.substring(stamp.length());
            }
            if (offset<0 || size<0 || offset>length || size>length-offset) throw new IOException("Invalid executable region");
            String hash;
            try (RandomAccessFile in=new RandomAccessFile(source,"r")) {
                in.seek(offset);
                hash=sha256(new InputStream() {
                    long left=size;
                    @Override public int read() throws IOException {
                        if (left==0) return -1;
                        int b=in.read(); if (b<0) throw new EOFException(); left--; return b;
                    }
                    @Override public int read(byte[] b,int at,int n) throws IOException {
                        if (left==0) return -1;
                        int got=in.read(b,at,(int)Math.min(left,n));
                        if (got<0) throw new EOFException(); left-=got; return got;
                    }
                });
            }
            reads++;
            if (source.length()!=length || source.lastModified()!=time) throw new IOException("Executable changed during check");
            if (values.size()>=128) values.clear();
            values.setProperty(key,stamp+hash); dirty=true;
            return hash;
        }
        public void save() throws IOException {
            if (!dirty || file==null) return;
            File stage=new File(file.getPath()+".part");
            try (FileOutputStream out=new FileOutputStream(stage)) { values.store(out,"Executable identity cache"); out.getFD().sync(); }
            Files.move(stage.toPath(),file.toPath(),StandardCopyOption.REPLACE_EXISTING);
            dirty=false;
        }
    }
    private static File child(File folder,String name) {
        File exact=new File(folder,name);
        if (exact.exists()) return exact;
        File[] files=folder.listFiles();
        if (files!=null) for (File f:files) if (f.getName().equalsIgnoreCase(name)) return f;
        return exact;
    }
    private static void file(Result out,Cache cache,File file,String name,String mod,String scope,boolean required) {
        if (!file.isFile()) { if (required) out.missing++; return; }
        try { digest(out,name,mod,scope,cache.hash(file,0,file.length())); }
        catch (IOException | RuntimeException e) {
            out.unreadable++;
            if (scope.equals("base")) out.baseUnreadable++;
            out.errors.add(scope+"/"+name+": "+e);
        }
    }
    private static void digest(Result out,String name,String mod,String scope,String hash) {
        if (scope.equals("base")) out.baseHashes.put(name,hash);
        if (!reference(name,hash)) {
            Finding finding=new Finding(name,mod,hash,scope);
            for (Finding existing:out.unsupported) if (existing.key().equals(finding.key())) return;
            out.unsupported.add(finding);
        }
    }
    public static Result check(File game,File mod,String title,Map<String,String> imported,Cache cache,boolean suppressed) {
        Result out=new Result(); // legacy global suppression is intentionally ignored
        out.cache=cache;
        File bin=child(game,"Bin");
        for (String name:NAMES) file(out,cache,child(bin,name),name,null,"base",true);
        mod(out,mod,title,imported,cache);
        return out;
    }
    private static void mod(Result out,File mod,String title,Map<String,String> imported,Cache cache) {
        if (mod==null) return;
        out.oldMod=imported==null;
        for (String name:NAMES) {
            File actual=child(child(mod,"Bin"),name);
            // Both the originally discarded binary and a later replacement matter.
            String hash=imported==null ? null : imported.get(name);
            if (hash!=null && hash.matches("[0-9a-f]{64}")) digest(out,name,title,"mod:"+mod.getName(),hash);
            file(out,cache,actual,name,title,"mod:"+mod.getName(),false);
        }
    }
    /** Stored ZIP launches use the same bounded ZMI1 regions as GameScripts and the native mount. */
    public static Result checkMounted(File index,File archive,File sidecar,File mod,String title,
                                      Map<String,String> imported,Cache cache,boolean suppressed) throws IOException {
        Result out=new Result(); // legacy flag must not hide a new file/hash/scope
        out.cache=cache;
        long length=index.length();
        if (length<48 || length>32*1024*1024) throw new IOException("Invalid executable mount index");
        ByteBuffer b=ByteBuffer.wrap(Files.readAllBytes(index.toPath())).order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt()!=0x31494d5a) throw new IOException("Invalid executable mount magic");
        long count=b.getInt() & 0xffffffffL, archiveSize=b.getLong();
        if (archiveSize!=archive.length() || count>200000 || count>(length-48)/34) throw new IOException("Invalid executable mount inventory");
        b.position(48); Set<String> seen=new HashSet<>();
        for (long i=0;i<count;i++) {
            if (b.remaining()<34) throw new IOException("Truncated executable mount record");
            long offset=b.getLong(), size=b.getLong(); b.getInt(); int flags=b.getInt(); b.getLong();
            int n=b.getShort() & 65535;
            if (n==0 || n>b.remaining()) throw new IOException("Invalid executable mount name");
            byte[] raw=new byte[n]; b.get(raw);
            String path=new String(raw,StandardCharsets.UTF_8).replace('\\','/');
            for (String name:NAMES) if (path.equalsIgnoreCase("Bin/"+name)) {
                if (!seen.add(name) || (flags & ~1)!=0) throw new IOException("Ambiguous executable mount record");
                File source=flags==1 ? new File(sidecar,path) : archive;
                if (flags==1) {
                    offset=0;
                    if (!source.getCanonicalPath().startsWith(sidecar.getCanonicalPath()+File.separator)) throw new IOException("Invalid executable sidecar");
                }
                try { digest(out,name,null,"base",cache.hash(source,offset,size)); }
                catch (IOException | RuntimeException e) { out.unreadable++; out.baseUnreadable++; out.errors.add("base/"+name+": "+e); }
            }
        }
        if (b.hasRemaining()) throw new IOException("Trailing executable mount records");
        out.missing=NAMES.length-seen.size();
        mod(out,mod,title,imported,cache);
        return out;
    }
}
