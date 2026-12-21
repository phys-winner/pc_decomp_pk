package org.painkiller.port;

import java.io.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

/** Content fingerprints only; never evaluates game code. All paths are relative to Data. */
final class GameScripts {
    private static final int ENTRY_LIMIT = 16 * 1024 * 1024;
    private static final long TOTAL_LIMIT = 256L * 1024 * 1024;
    final boolean modded;
    final List<String> changed;
    final boolean modLoader;

    private GameScripts(List<String> changed, boolean modLoader) {
        this.changed = Collections.unmodifiableList(changed);
        this.modLoader = modLoader;
        modded = !changed.isEmpty();
    }

    boolean conflicts(Set<String> layerPaths) {
        if (modLoader) return true;
        Set<String> normalized = new HashSet<>();
        for (String p : layerPaths) {
            p = p.replace('\\', '/').toLowerCase(Locale.ROOT);
            if (p.startsWith("data/")) p = p.substring(5);
            normalized.add(p);
        }
        for (String p : changed) if (normalized.contains(p)) return true;
        return false;
    }

    private static String path(String value) throws IOException {
        String p = value.replace('\\', '/').toLowerCase(Locale.ROOT);
        if (p.startsWith("/") || p.indexOf(':') >= 0 || p.indexOf('\0') >= 0)
            throw new IOException("invalid script path");
        for (String part : p.split("/", -1)) if (part.equals("..") || part.equals("."))
            throw new IOException("invalid script component");
        return p;
    }

    private static File child(File folder, String name) throws IOException {
        File[] children = folder.listFiles();
        if (children == null) throw new IOException("cannot list " + folder);
        for (File f : children) if (f.getName().equalsIgnoreCase(name)) {
            if (Files.isSymbolicLink(f.toPath())) throw new IOException("symlink " + f);
            return f;
        }
        return null;
    }

    private static final class Source {
        final File file;
        final long offset;
        final int size, stored;
        final boolean compressed;
        Source(File f, long o, int s, int n, boolean c) { file=f; offset=o; size=s; stored=n; compressed=c; }
        byte[] read() throws IOException {
            byte[] out = new byte[size];
            try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
                in.seek(offset);
                if (!compressed) { in.readFully(out); return out; }
                byte[] input = new byte[stored];
                in.readFully(input);
                Inflater z = new Inflater();
                try {
                    z.setInput(input);
                    int at = 0;
                    while (at < size) {
                        int n = z.inflate(out, at, size-at);
                        if (n == 0) break;
                        at += n;
                    }
                    // A spare byte distinguishes exact output from a bomb with a false declared size.
                    byte[] extra = new byte[1];
                    int more = z.inflate(extra);
                    if (at != size || more != 0 || !z.finished() || z.getRemaining() != 0)
                        throw new IOException("bad zlib length " + file);
                } catch (DataFormatException e) { throw new IOException("bad zlib " + file, e); }
                finally { z.end(); }
            }
            return out;
        }
    }

    private static long u32(ByteBuffer b) throws IOException {
        if (b.remaining() < 4) throw new IOException("truncated pak index");
        return b.getInt() & 0xffffffffL;
    }

    private static void pak(File file, boolean scripts, Map<String,Source> effective, long[] total) throws IOException {
        pak(file, 0, file.length(), scripts, effective, total);
    }

    /** An unrelated broken pack must not discard a detected custom LScripts loader. */
    private static void otherPak(File file, long start, long length,
                                 Map<String,Source> effective, long[] total) {
        Map<String,Source> entries = new TreeMap<>();
        long[] size = {total[0]};
        try {
            if (Files.isSymbolicLink(file.toPath())) throw new IOException("symlink pak");
            pak(file, start, length, false, entries, size);
            for (Source source : entries.values()) source.read();
            effective.putAll(entries);
            total[0] = size[0];
        } catch (IOException | RuntimeException e) {
            System.err.println("game scripts: skipped pak " + file.getName() + ": "
                + e.toString().replace('\n', ' ').replace('\r', ' '));
        }
    }

    private static void pak(File file, long start, long length, boolean scripts,
                            Map<String,Source> effective, long[] total) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(file,"r")) {
            if (start < 0 || length < 0 || start > f.length() || length > f.length()-start)
                throw new IOException("pak outside source");
            f.seek(start);
            if (length < 9) throw new IOException("short pak " + file);
            int flag = f.readUnsignedByte();
            if (flag > 1) throw new IOException("invalid pak flag");
            byte[] header = new byte[4]; f.readFully(header);
            long directory = u32(ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN));
            if (directory < 5 || directory > length-4 || length-directory > 32*1024*1024)
                throw new IOException("invalid pak directory");
            byte[] bytes = new byte[(int)(length-directory)]; f.seek(start+directory); f.readFully(bytes);
            ByteBuffer b = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
            long count = u32(b);
            if (count > 200000 || count > b.remaining()/16) throw new IOException("invalid pak count");
            for (int i=0; i<count; i++) {
                long n = u32(b);
                if (n == 0 || n > 4096 || n > b.remaining()-12) throw new IOException("invalid pak name");
                byte[] name = new byte[(int)n]; b.get(name);
                for (int k=0; k<n; k++) name[k] ^= (byte)(i+n%5+2*(k+n));
                String p = path(new String(name, StandardCharsets.ISO_8859_1));
                long offset=u32(b), size=u32(b), stored=u32(b);
                long disk = flag != 0 ? stored : size;
                if (size == 0) continue; // Directory records do not address file data.
                if (offset < 5 || offset > directory || disk > directory-offset)
                    throw new IOException("pak entry outside data");
                if (scripts) p = "lscripts/" + p;
                if (!p.startsWith("lscripts/")) continue;
                if (size > ENTRY_LIMIT || stored > ENTRY_LIMIT || (total[0] += size) > TOTAL_LIMIT)
                    throw new IOException("script size limit");
                effective.put(p, new Source(file,start+offset,(int)size,(int)stored,flag != 0));
            }
        }
    }

    private static void loose(File folder, String prefix, Map<String,Source> out, long[] total, int depth) throws IOException {
        if (depth > 64) throw new IOException("script tree too deep");
        File[] children=folder.listFiles();
        if (children == null) throw new IOException("cannot list " + folder);
        Arrays.sort(children, Comparator.comparing(File::getName));
        for (File f : children) {
            if (Files.isSymbolicLink(f.toPath())) continue;
            String p=path(prefix+f.getName());
            if (f.isDirectory()) loose(f,p+"/",out,total,depth+1);
            else if (f.isFile()) {
                long n=f.length();
                if (n > ENTRY_LIMIT || (total[0] += n) > TOTAL_LIMIT || out.size() > 200000)
                    throw new IOException("loose script size limit");
                out.put(p,new Source(f,0,(int)n,(int)n,false));
            }
        }
    }

    private static boolean ignored(String p) {
        String name=p.substring(p.lastIndexOf('/')+1);
        return name.startsWith("lang_") && name.endsWith(".txt") || name.startsWith("credits") && name.endsWith(".txt")
            || name.equals("vssver.scc") || name.equals("local.lua") || p.startsWith("lscripts/editor/")
            || name.endsWith(".editor") || name.endsWith(".bak") || name.endsWith(".tmp") || name.endsWith("~");
    }

    /** Metadata cache is scoped to the APK build and the complete pak/loose inventory. */
    static GameScripts inspectCached(File folder, InputStream manifest, File cache, long build) throws IOException {
        byte[] stock;
        try (InputStream in = manifest; ByteArrayOutputStream out = new ByteArrayOutputStream()) {
            byte[] buffer = new byte[8192];
            for (int n; (n=in.read(buffer)) != -1;) {
                if (out.size()+n > 4*1024*1024) throw new IOException("stock manifest too large");
                out.write(buffer,0,n);
            }
            stock=out.toByteArray();
        }
        File data=folder.getName().equalsIgnoreCase("data") ? folder : child(folder,"data");
        if (data == null) throw new IOException("missing Data");
        TreeMap<String,Source> inventory=new TreeMap<>();
        File tree=child(data,"lscripts");
        if (tree != null) loose(tree,"lscripts/",inventory,new long[]{0},0);
        File[] files=data.listFiles();
        if (files == null) throw new IOException("cannot list Data");
        StringBuilder metadata=new StringBuilder("game-scripts-v5\n").append(build).append('\n')
            .append(data.getCanonicalPath()).append('\n');
        Arrays.sort(files,Comparator.comparing(File::getName));
        for (File f:files) if (f.getName().toLowerCase(Locale.ROOT).endsWith(".pak")) {
            if (Files.isSymbolicLink(f.toPath())) throw new IOException("symlink pak");
            metadata.append(f.getCanonicalPath()).append(':').append(f.length()).append(':').append(f.lastModified()).append('\n');
        }
        for (Map.Entry<String,Source> e:inventory.entrySet()) {
            File f=e.getValue().file;
            metadata.append(e.getKey()).append(':').append(f.length()).append(':').append(f.lastModified()).append('\n');
        }
        String key;
        try {
            java.security.MessageDigest digest=java.security.MessageDigest.getInstance("SHA-256");
            digest.update(stock); digest.update(metadata.toString().getBytes(StandardCharsets.UTF_8));
            StringBuilder hex=new StringBuilder();
            for (byte b:digest.digest()) hex.append(String.format(Locale.ROOT,"%02x",b & 255));
            key=hex.toString();
        } catch (java.security.NoSuchAlgorithmException e) { throw new IOException(e); }
        try (DataInputStream in=new DataInputStream(new BufferedInputStream(new FileInputStream(cache)))) {
            if (in.readUTF().equals(key)) {
                int count=in.readInt();
                if (count < 0 || count > 200000) throw new IOException("bad cached count");
                List<String> changed=new ArrayList<>();
                for (int i=0;i<count;i++) changed.add(path(in.readUTF()));
                boolean modLoader=in.readBoolean();
                if (in.read() != -1) throw new IOException("trailing cache bytes");
                return new GameScripts(changed,modLoader);
            }
        } catch (IOException ignored) { /* Missing/stale/truncated cache: inspect original files. */ }
        GameScripts result=inspect(folder,new ByteArrayInputStream(stock));
        File temporary=null;
        try {
            Files.createDirectories(cache.getAbsoluteFile().getParentFile().toPath());
            temporary=File.createTempFile("game-scripts-", ".tmp",cache.getAbsoluteFile().getParentFile());
            try (DataOutputStream out=new DataOutputStream(new BufferedOutputStream(new FileOutputStream(temporary)))) {
                out.writeUTF(key); out.writeInt(result.changed.size());
                for (String p:result.changed) out.writeUTF(p);
                out.writeBoolean(result.modLoader);
            }
            Files.move(temporary.toPath(),cache.toPath(),StandardCopyOption.ATOMIC_MOVE,StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException ignored) { /* A read-only cache must not affect game detection. */ }
        finally { if (temporary != null) temporary.delete(); }
        return result;
    }

    private static Map<String,long[]> stock(InputStream manifest) throws IOException {
        Map<String,long[]> stock=new HashMap<>();
        try (BufferedReader r=new BufferedReader(new InputStreamReader(manifest,StandardCharsets.UTF_8))) {
            for (String line; (line=r.readLine()) != null;) {
                String[] parts=line.split(" ",3);
                try {
                    if (parts.length != 3) throw new NumberFormatException();
                    stock.put(path(parts[2]),new long[]{Long.parseLong(parts[1]),Long.parseLong(parts[0],16)});
                } catch (NumberFormatException e) { throw new IOException("bad stock manifest",e); }
            }
        }
        return stock;
    }

    /** Same ZMI1 regions used by zipmount.c; the launcher owns the archive descriptor.
     * Reopening /proc/self/fd gives each RandomAccessFile an independent seek cursor. */
    static GameScripts inspectMounted(File index, File archive, File sidecar, InputStream manifest) throws IOException {
        return inspectMounted(index,archive,sidecar,null,manifest);
    }

    static GameScripts inspectMounted(File index, File archive, File sidecar, File mod, InputStream manifest) throws IOException {
        Map<String,long[]> stock = stock(manifest);
        long length = index.length();
        if (length < 48 || length > 32*1024*1024) throw new IOException("invalid mount index size");
        ByteBuffer b = ByteBuffer.wrap(Files.readAllBytes(index.toPath())).order(ByteOrder.LITTLE_ENDIAN);
        if (b.remaining() != length || b.getInt() != 0x31494d5a) throw new IOException("invalid mount index");
        long count = u32(b), archiveSize = b.getLong();
        if (archiveSize < 0 || archiveSize != archive.length() || count > 200000 || count > (length-48)/34)
            throw new IOException("invalid mount inventory");
        b.position(48);
        // Values are backing-file offset and bounded length (PAKs can exceed 2 GiB).
        Map<String,File> files = new TreeMap<>();
        Map<String,long[]> regions = new HashMap<>();
        for (long i=0; i<count; i++) {
            if (b.remaining() < 34) throw new IOException("truncated mount record");
            long offset=b.getLong(), size=b.getLong();
            b.getInt(); // CRC is checked against the stock manifest for effective scripts.
            int flags=b.getInt(); b.getLong();
            int n=b.getShort() & 65535;
            if (n == 0 || n > b.remaining()) throw new IOException("invalid mount name");
            byte[] name=new byte[n]; b.get(name);
            String original=new String(name,StandardCharsets.UTF_8), p=path(original);
            if (offset < 0 || size < 0 || (flags & ~1) != 0)
                throw new IOException("invalid mount region");
            File source=archive;
            if (flags == 1) {
                source=new File(sidecar,original);
                offset=0;
                if (!source.getCanonicalPath().startsWith(sidecar.getCanonicalPath()+File.separator))
                    throw new IOException("invalid sidecar path");
            }
            if (!p.startsWith("data/")) continue;
            p=p.substring(5);
            if (!p.startsWith("lscripts/") && !((p.endsWith(".pak") || mod != null && p.endsWith(".pkm")) && p.indexOf('/') < 0)) continue;
            if (offset > source.length() || size > source.length()-offset)
                throw new IOException("mount region outside source");
            if (files.put(p,source) != null) throw new IOException("duplicate mount path");
            regions.put(p,new long[]{offset,size});
        }
        if (b.hasRemaining() || !files.containsKey("lscripts.pak")) throw new IOException("incomplete mount index");
        File data=sidecar.isDirectory() ? child(sidecar,"data") : null;
        if (data != null) {
            File[] loosePacks=data.listFiles();
            if (loosePacks == null) throw new IOException("cannot list mounted Data");
            for (File f:loosePacks) if (f.getName().toLowerCase(Locale.ROOT).endsWith(".pak") || mod != null && packName(f.getName())) {
                String p=path(f.getName()); files.put(p,f); regions.put(p,new long[]{0,f.length()});
            }
        }
        File tree=data == null ? null : child(data,"lscripts");
        Map<String,Source> looseFiles=new TreeMap<>(); long[] looseTotal={0};
        if (tree != null) loose(tree,"lscripts/",looseFiles,looseTotal,0);
        for (Map.Entry<String,Source> entry:looseFiles.entrySet()) {
            Source s=entry.getValue(); files.put(entry.getKey(),s.file); regions.put(entry.getKey(),new long[]{0,s.size});
        }
        if (mod != null) addLayer(mod,files,regions);
        return compare(stock,readEffective(files,regions,mod!=null),mod!=null);
    }

    private static boolean packName(String name) {
        String p=name.toLowerCase(Locale.ROOT);
        return p.endsWith(".pak") || p.endsWith(".pkm");
    }

    private static void addLayer(File root,Map<String,File> files,Map<String,long[]> regions) throws IOException {
        File data=root.getName().equalsIgnoreCase("data") ? root : child(root,"data");
        if (data==null) return;
        File[] children=data.listFiles();
        if (children==null) throw new IOException("cannot list layered Data");
        for (File f:children) if (f.isFile() && packName(f.getName())) {
            if (Files.isSymbolicLink(f.toPath())) throw new IOException("symlink pak");
            String p=path(f.getName()); files.put(p,f); regions.put(p,new long[]{0,f.length()});
        }
        File tree=child(data,"lscripts");
        Map<String,Source> inventory=new TreeMap<>();
        if (tree!=null) loose(tree,"lscripts/",inventory,new long[]{0},0);
        for (Map.Entry<String,Source> entry:inventory.entrySet()) {
            Source s=entry.getValue(); files.put(entry.getKey(),s.file); regions.put(entry.getKey(),new long[]{0,s.size});
        }
    }

    private static Map<String,Source> readEffective(Map<String,File> files,Map<String,long[]> regions,boolean strict) throws IOException {
        if (!files.containsKey("lscripts.pak")) throw new IOException("missing LScripts.pak");
        Map<String,Source> effective=new TreeMap<>(); long[] total={0};
        // Match the native/loose reader's pack order, then override with loose mount files.
        List<String> packs;
        if (strict) {
            // These are the PAKs registered by the stock executable; arbitrary new PAKs are inert.
            packs=Arrays.asList("lscripts.pak","levels.pak","scripts.pak","textures.pak","textures1.pak",
                "textures2.pak","shaders.pak","maps.pak","maps1.pak","maps2.pak","items.pak",
                "models.pak","models1.pak","fonts.pak","sounds.pak","sounds1.pak");
        } else {
            packs=new ArrayList<>(files.keySet());
            packs.remove("lscripts.pak"); packs.add("lscripts.pak");
        }
        for (String p:packs) if (!p.startsWith("lscripts/") && !p.endsWith(".pkm")) {
            if (!files.containsKey(p)) continue;
            long[] region=regions.get(p);
            if (p.equals("lscripts.pak")) pak(files.get(p),region[0],region[1],true,effective,total);
            else if (strict) pak(files.get(p),region[0],region[1],false,effective,total);
            else otherPak(files.get(p),region[0],region[1],effective,total);
        }
        // Native mod launches enumerate PKMs in case-folded name order, after the stock PAKs.
        for (String p:files.keySet()) if (p.endsWith(".pkm") && p.indexOf('/')<0) {
            long[] region=regions.get(p);
            pak(files.get(p),region[0],region[1],false,effective,total);
        }
        for (String p:files.keySet()) if (p.startsWith("lscripts/")) {
            long[] region=regions.get(p);
            if (region[1] > ENTRY_LIMIT || (total[0]+=region[1]) > TOTAL_LIMIT)
                throw new IOException("mounted script size limit");
            effective.put(p,new Source(files.get(p),region[0],(int)region[1],(int)region[1],false));
        }
        return effective;
    }

    /** Whole same-name packs replace the lower pack before indexing; loose files override all packs. */
    static GameScripts inspectEffective(File base,File mod,InputStream manifest) throws IOException {
        if (mod==null) return inspect(base,manifest);
        Map<String,File> files=new TreeMap<>(); Map<String,long[]> regions=new HashMap<>();
        addLayer(base,files,regions); addLayer(mod,files,regions);
        return compare(stock(manifest),readEffective(files,regions,true),true);
    }

    static GameScripts inspect(File folder, InputStream manifest) throws IOException {
        Map<String,long[]> stock=stock(manifest);
        File data=folder.getName().equalsIgnoreCase("data") ? folder : child(folder,"data");
        if (data == null) throw new IOException("missing Data");
        File main=child(data,"lscripts.pak");
        if (main == null) throw new IOException("missing LScripts.pak");
        Map<String,Source> effective=new TreeMap<>();
        long[] total={0};
        File[] files=data.listFiles();
        if (files == null) throw new IOException("cannot list Data");
        Arrays.sort(files,Comparator.comparing(f -> f.getName().toLowerCase(Locale.ROOT)));
        // The format permits slash paths. Inspect only indexes of other packs, never their payloads.
        for (File f:files) if (!f.equals(main) && f.getName().toLowerCase(Locale.ROOT).endsWith(".pak")) {
            otherPak(f,0,f.length(),effective,total);
        }
        pak(main,true,effective,total);
        File tree=child(data,"lscripts");
        if (tree != null) loose(tree,"lscripts/",effective,total,0);
        return compare(stock,effective);
    }

    private static GameScripts compare(Map<String,long[]> stock, Map<String,Source> effective) throws IOException {
        return compare(stock,effective,false);
    }

    private static GameScripts compare(Map<String,long[]> stock, Map<String,Source> effective, boolean complete) throws IOException {
        List<String> changed=new ArrayList<>();
        boolean modLoader=false;
        for (Map.Entry<String,Source> e:effective.entrySet()) {
            String p=e.getKey(); Source s=e.getValue();
            if (ignored(p)) continue;
            long[] expected=stock.get(p);
            byte[] bytes=null;
            boolean differs=expected == null || expected[0] != s.size;
            if (!differs) {
                bytes=s.read(); CRC32 crc=new CRC32(); crc.update(bytes);
                differs=expected[1] != crc.getValue();
            }
            if (differs) {
                // Validate changed payloads too, including those rejected by size first.
                if (bytes == null) bytes=s.read();
                changed.add(p);
                if (p.equals("lscripts/loader.lua")) modLoader=true;
            }
        }
        if (complete) for (String p:stock.keySet()) if (!ignored(p) && !effective.containsKey(p)) {
            changed.add(p);
            if (p.equals("lscripts/loader.lua")) modLoader=true;
        }
        Collections.sort(changed);
        return new GameScripts(changed,modLoader);
    }
}
