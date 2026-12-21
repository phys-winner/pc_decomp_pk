package org.painkiller.port.launcher;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.*;
import java.nio.file.*;
import java.util.*;
import java.util.zip.CRC32;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;
import org.painkiller.port.ExecutableCheck;

/** Inert, transactional payload importer. No executable from a mod is ever opened for execution. */
final class ModImport {
    interface Progress {
        void check() throws IOException;
        void update(long done, long total, String file);
    }
    static final class Result {
        final File folder;
        final boolean engineWarning;
        Result(File folder, boolean warning) { this.folder=folder; engineWarning=warning; }
    }
    private static final class Item {
        final String name;
        final long size, crc;
        final File file;
        final ModZip.Entry entry;
        String target;
        Item(String name, long size, long crc, File file, ModZip.Entry entry) {
            this.name=name; this.size=size; this.crc=crc; this.file=file; this.entry=entry;
        }
    }
    static String safe(String name) throws IOException {
        if (name.isEmpty() || name.startsWith("/") || name.indexOf('\\') >= 0
            || name.indexOf(':') >= 0 || name.indexOf('\0') >= 0) throw new IOException("Unsafe mod path: " + name);
        String check=name.endsWith("/") ? name.substring(0,name.length()-1) : name;
        for (String p:check.split("/",-1)) {
            if (p.isEmpty() || p.equals(".") || p.equals("..") || p.endsWith(".") || p.endsWith(" "))
                throw new IOException("Unsafe mod path: " + name);
            for (int i=0;i<p.length();i++) if (p.charAt(i)<32) throw new IOException("Unsafe mod path");
        }
        return name;
    }
    private static String lower(String s) { return s.toLowerCase(Locale.ROOT); }
    private static int depth(String s) { return s.isEmpty() ? 0 : s.split("/").length; }
    private static boolean content(String name) {
        return Arrays.asList("lscripts","maps","textures","models","sounds","music").contains(name)
            || name.endsWith(".pak") || name.endsWith(".pkm");
    }
    private static String root(List<Item> items) throws IOException {
        Map<String,Set<String>> candidates=new TreeMap<>();
        for (Item item:items) {
            String[] parts=item.name.split("/");
            String parent="";
            for (int i=0;i<parts.length;i++) {
                String part=parts[i];
                // Content markers must be direct children of the proposed content root.
                if (content(lower(part))) candidates.computeIfAbsent(parent,k->new HashSet<>()).add(lower(part));
                if (part.equalsIgnoreCase("data")) candidates.computeIfAbsent(parent+part+"/",k->new HashSet<>());
                parent+=part+"/";
            }
        }
        if (candidates.isEmpty()) throw new IOException("No Data or game content found");
        List<String> ranked=new ArrayList<>(candidates.keySet());
        ranked.sort((a,b)-> {
            int score=Integer.compare(candidates.get(b).size(),candidates.get(a).size());
            if (score!=0) return score;
            int levels=Integer.compare(depth(a),depth(b));
            return levels!=0 ? levels : a.compareTo(b);
        });
        String best=ranked.get(0);
        System.err.println("Mod content root: "+best+"; ranked by direct content markers, depth, lexical path: "+ranked);
        String trimmed=best.endsWith("/") ? best.substring(0,best.length()-1) : best;
        int slash=trimmed.lastIndexOf('/');
        if (trimmed.substring(slash+1).equalsIgnoreCase("data")) return "root:"+trimmed.substring(0,slash+1);
        return "content:"+best;
    }
    private static void collect(File folder, String prefix, List<Item> items, Progress progress, int depth) throws IOException {
        progress.check();
        if (depth>64 || Files.isSymbolicLink(folder.toPath())) throw new IOException("Symlink or excessively deep mod folder");
        File[] children=folder.listFiles();
        if (children==null) throw new IOException("Cannot list " + folder);
        Arrays.sort(children, Comparator.comparing(File::getName));
        for (File f:children) {
            progress.check();
            String name=safe(prefix+f.getName());
            if (Files.isSymbolicLink(f.toPath())) throw new IOException("Symlink in mod folder: " + name);
            if (f.isDirectory()) collect(f,name+"/",items,progress,depth+1);
            else if (f.isFile()) items.add(new Item(name,f.length(),-1,f,null));
            else throw new IOException("Unsupported mod file: " + name);
            if (items.size()>200000) throw new IOException("Too many mod files");
        }
    }
    private static boolean executable(String p) {
        return p.matches(".*\\.(exe|dll|asi|bat|cmd|msi|vbs|ps1)$");
    }
    /** Process death skips install's finally block. Only unpublished, app-named stages are owned here. */
    static int cleanupStaging(File mods, java.util.function.BooleanSupplier busy) throws IOException {
        if (busy.getAsBoolean()) return 0;
        File[] children=mods.listFiles();
        if (children==null) {
            if (mods.exists()) throw new IOException("Cannot list " + mods);
            return 0;
        }
        int removed=0;
        for (File child:children) if (child.getName().matches("[a-z0-9]{20}\\.part")) {
            if (busy.getAsBoolean()) break;
            delete(child); removed++;
        }
        return removed;
    }
    static Result install(File source, File mods, String id, Progress progress) throws IOException {
        if (!id.matches("[a-z0-9]{20}")) throw new IOException("Invalid mod id");
        progress.check();
        Files.createDirectories(mods.toPath());
        if (Files.isSymbolicLink(mods.toPath())) throw new IOException("Symlink mod destination");
        File target=new File(mods,id), part=new File(mods,id+".part");
        // A fresh id never replaces an installed mod or a player's staging directory.
        if (target.exists() || !part.mkdir()) throw new IOException("Mod destination already exists");
        boolean published=false;
        ModZip zip=null;
        try {
            List<Item> items=new ArrayList<>();
            if (Files.isSymbolicLink(source.toPath())) throw new IOException("Symlink mod source");
            if (source.isDirectory()) {
                if (mods.getCanonicalPath().startsWith(source.getCanonicalPath()+File.separator)
                    || mods.getCanonicalFile().equals(source.getCanonicalFile())) throw new IOException("Choose the mod folder, not its destination parent");
                collect(source,"",items,progress,0);
            } else {
                try (InputStream in=new FileInputStream(source)) {
                    byte[] signature=new byte[6]; int n=in.read(signature);
                    if (n>=4 && (signature[0]=='R' && signature[1]=='a' && signature[2]=='r' && signature[3]=='!'
                        || signature[0]=='7' && signature[1]=='z' && signature[2]==(byte)0xbc && signature[3]==(byte)0xaf))
                        throw new IOException("RAR/7z: unpack with a file manager, then add the folder");
                }
                zip=new ModZip(FileChannel.open(source.toPath(),StandardOpenOption.READ));
                for (ModZip.Entry e:zip.entries) {
                    progress.check(); safe(e.originalName);
                    if (e.encrypted()) throw new Failure(Failure.ENCRYPTED,e.name);
                    if (!e.directory()) items.add(new Item(e.name,e.size,e.crc,null,e));
                    if (items.size()>200000) throw new IOException("Too many mod files");
                }
            }
            // Refuse ambiguous Windows names, including file/directory collisions, before copying.
            Set<String> names=new HashSet<>(), directories=new HashSet<>();
            for (Item item:items) {
                String p=lower(item.name);
                if (!names.add(p)) throw new IOException("Duplicate mod path (ignoring case): " + item.name);
                for (int i=p.indexOf('/');i>=0;i=p.indexOf('/',i+1)) directories.add(p.substring(0,i));
            }
            for (String p:names) if (directories.contains(p)) throw new IOException("File/directory collision: " + p);
            String found=root(items); boolean content=found.startsWith("content:");
            String prefix=found.substring(found.indexOf(':')+1), folded=lower(prefix);
            long total=0; int files=0; boolean warning=false;
            Map<String,String> executables=new TreeMap<>();
            // Canonical spelling of every directory prevents Data/data splitting on Linux.
            Map<String,String> spelling=new HashMap<>();
            for (Item item:items) {
                progress.check();
                if (!lower(item.name).startsWith(folded)) continue;
                String relative=item.name.substring(prefix.length());
                if (content && !lower(relative).startsWith("bin/")) relative="Data/"+relative;
                String p=lower(relative);
                if (p.equals("bin/engine.dll") || p.equals("bin/painkiller.exe")) {
                    // Executables are discarded below. Preserve their actual identity first;
                    // an archive's directory CRC alone does not establish a reference file.
                    final long[] count={0}; final CRC32 crc=new CRC32();
                    String hash;
                    try (InputStream raw=zip!=null ? zip.open(item.entry) : new FileInputStream(item.file);
                         InputStream in=new FilterInputStream(raw) {
                             @Override public int read(byte[] b,int at,int n) throws IOException {
                                 progress.check(); int got=super.read(b,at,n);
                                 if (got>0) {
                                     count[0]+=got;
                                     if (count[0]>item.size) throw new IOException("Mod executable grew");
                                     crc.update(b,at,got);
                                 }
                                 return got;
                             }
                         }) { hash=ExecutableCheck.sha256(in); }
                    if (count[0]!=item.size || item.crc>=0 && crc.getValue()!=item.crc) {
                        throw new IOException("Mod size/CRC mismatch: " + item.name);
                    }
                    String name=p.equals("bin/engine.dll") ? "Engine.dll" : "Painkiller.exe";
                    executables.put(name,hash);
                    warning|=!ExecutableCheck.reference(name,hash);
                }
                if (executable(p)) continue;
                if (p.startsWith("bin/") && !p.matches(".*\\.(ini|lua|cfg|txt)$")) continue;
                if (!p.startsWith("data/") && !p.startsWith("bin/")) continue;
                StringBuilder canonical=new StringBuilder(); String key="";
                for (String segment:relative.split("/")) {
                    if (key.isEmpty()) segment=segment.equalsIgnoreCase("data") ? "Data" : "Bin";
                    if (p.equals("bin/config.ini") && !key.isEmpty()) segment="config.ini";
                    key+=lower(segment)+"/";
                    String actual=spelling.get(key);
                    if (actual==null) { actual=segment; spelling.put(key,actual); }
                    if (canonical.length()>0) canonical.append('/'); canonical.append(actual);
                }
                item.target=canonical.toString();
                if (item.size<0 || item.size>Long.MAX_VALUE-total-67108864L) throw new IOException("Mod size overflow");
                total+=item.size; files++;
            }
            if (files==0) throw new IOException("No usable mod files");
            if (mods.getUsableSpace()<total+67108864L) throw new Failure(Failure.FULL,null,total+67108864L,mods.getUsableSpace());
            long done=0; byte[] buffer=new byte[65536];
            for (Item item:items) if (item.target!=null) {
                progress.check();
                File outFile=new File(part,item.target);
                Files.createDirectories(outFile.getParentFile().toPath());
                long count=0; CRC32 crc=new CRC32();
                try (InputStream in=zip!=null ? zip.open(item.entry) : new FileInputStream(item.file);
                     FileOutputStream out=new FileOutputStream(outFile)) {
                    for (int n;(n=in.read(buffer))!=-1;) {
                        progress.check(); count+=n;
                        if (count>item.size) throw new IOException("Mod file grew: " + item.name);
                        out.write(buffer,0,n); crc.update(buffer,0,n); done+=n;
                        progress.update(done,total,item.target);
                    }
                    out.getFD().sync();
                }
                if (count!=item.size || item.crc>=0 && crc.getValue()!=item.crc) throw new IOException("Mod size/CRC mismatch: " + item.name);
            }
            String title=source.getName().replaceFirst("(?i)\\.(zip|7z|rar)$", "").replaceAll("[\\p{Cntrl}]", "").trim();
            if (title.isEmpty()) title="Mod";
            if (title.length()>160) title=title.substring(0,160);
            StringBuilder exeJson=new StringBuilder("{");
            for (Map.Entry<String,String> exe:executables.entrySet()) {
                if (exeJson.length()>1) exeJson.append(',');
                exeJson.append(quote(exe.getKey())).append(':').append(quote(exe.getValue()));
            }
            exeJson.append('}');
            String json="{\"id\":"+quote(id)+",\"title\":"+quote(title)+",\"source\":"+quote(source.getName())
                +",\"size\":"+total+",\"files\":"+files+",\"added\":"+System.currentTimeMillis()+",\"engineWarning\":"+warning
                +",\"executables\":"+exeJson+"}\n";
            try (FileOutputStream out=new FileOutputStream(new File(part,"mod.json"))) {
                out.write(json.getBytes(StandardCharsets.UTF_8)); out.getFD().sync();
            }
            progress.check();
            if (!part.renameTo(target)) throw new IOException("Cannot publish mod");
            published=true;
            return new Result(target,warning);
        } finally {
            try { if (zip!=null) zip.close(); }
            finally { if (!published) delete(part); }
        }
    }
    private static String quote(String s) {
        StringBuilder out=new StringBuilder("\"");
        for (int i=0;i<s.length();i++) {
            char c=s.charAt(i);
            if (c=='"' || c=='\\') out.append('\\');
            if (c<32) out.append(String.format(Locale.ROOT,"\\u%04x",(int)c)); else out.append(c);
        }
        return out.append('"').toString();
    }
    /** Unpublish atomically before deleting children: even an interrupted erase cannot run a partial mod. */
    static File retire(File folder) throws IOException {
        if (!folder.getName().matches("[a-z0-9]{20}") || Files.isSymbolicLink(folder.toPath()) || !folder.isDirectory())
            throw new IOException("Invalid installed mod folder");
        File stage=new File(folder.getParentFile(),folder.getName()+".part");
        if (Files.exists(stage.toPath(),LinkOption.NOFOLLOW_LINKS) || !folder.renameTo(stage)) throw new IOException("Cannot retire mod before deletion");
        return stage;
    }
    static void delete(File file) throws IOException {
        if (!Files.isSymbolicLink(file.toPath()) && file.isDirectory()) {
            File[] children=file.listFiles();
            if (children==null) throw new IOException("Cannot list " + file);
            for (File child:children) delete(child);
        }
        if (file.exists() && !file.delete()) throw new IOException("Cannot remove " + file);
    }
}

/** A ZIP archive read through its central directory, for importing a game (Install) and for
 *  playing from a stored archive (StoredArchive): ZIP64 (games are over 2 GB), names with either
 *  slash in UTF-8 or the DOS code page, and the methods archivers use for game files: stored,
 *  Deflate and Deflate64 (Windows Explorer's compressed folders write it for large files, and
 *  Android has no decoder of it). Plain Java over a FileChannel, from the Heroes V port. */
final class ModZip implements Closeable {
    static final int STORED = 0, DEFLATE = 8, DEFLATE64 = 9;

    static final class Entry {
        final String name;   /* '/' between folders, a folder's ends with one */
        final String originalName; /* Before separator normalization; strict importers reject backslashes. */
        final int method, flags;
        final long crc, packedSize, size, header;
        final long time;     /* last modification, ms since 1970; 0 unknown */

        Entry(String name, int method, int flags, long crc, long packedSize, long size, long header, long time) {
            this.originalName = name;
            this.name = name.replace('\\', '/');
            this.method = method;
            this.flags = flags;
            this.crc = crc;
            this.packedSize = packedSize;
            this.size = size;
            this.header = header;
            this.time = time;
        }

        boolean directory() { return name.endsWith("/"); }
        boolean encrypted() { return (flags & 1) != 0; }
    }

    private final FileChannel channel;
    private final long length;
    final List<Entry> entries;

    ModZip(FileChannel channel) throws IOException {
        this.channel = channel;
        length = channel.size();
        entries = directory();
    }

    @Override public void close() throws IOException { channel.close(); }

    private ByteBuffer read(long at, int n) throws IOException {
        if (at < 0 || n < 0 || at + n > length) throw notZip();
        ByteBuffer b = ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
        while (b.hasRemaining())
            if (channel.read(b, at + b.position()) < 0) throw new EOFException();
        b.flip();
        return b;
    }

    private static Failure notZip() { return new Failure(Failure.NOT_ZIP, null); }

    private List<Entry> directory() throws IOException {
        if (length < 22) throw notZip();
        /* The end record with the longest comment, and the ZIP64 locator before it. */
        int tail = (int) Math.min(length, 22 + 0xFFFF + 20);
        long tailAt = length - tail;
        ByteBuffer t = read(tailAt, tail);
        int end = -1;
        for (int i = tail - 22; i >= 0 && end < 0; --i)
            if (t.getInt(i) == 0x06054b50 && i + 22 + (t.getShort(i + 20) & 0xFFFF) <= tail) end = i;
        if (end < 0) throw notZip();
        long count = t.getShort(end + 10) & 0xFFFF;
        long size = t.getInt(end + 12) & 0xFFFFFFFFL, offset = t.getInt(end + 16) & 0xFFFFFFFFL;
        int disk = t.getShort(end + 4) & 0xFFFF, directoryDisk = t.getShort(end + 6) & 0xFFFF;
        long directoryEnd = tailAt + end;   /* where the directory ends: the end record or ZIP64's */
        if (end >= 20 && t.getInt(end - 20) == 0x07064b50) {
            if (t.getInt(end - 20 + 16) > 1) throw new Failure(Failure.SPLIT, null);
            /* The ZIP64 record is right before its locator unless it carries
             * extensible data; data before the archive moves it (below). */
            long at = tailAt + end - 20 - 56;
            if (at < 0 || read(at, 4).getInt(0) != 0x06064b50) at = t.getLong(end - 20 + 8);
            ByteBuffer z = read(at, 56);
            if (z.getInt(0) != 0x06064b50) throw notZip();
            disk = z.getInt(16);
            directoryDisk = z.getInt(20);
            count = z.getLong(32);
            size = z.getLong(40);
            offset = z.getLong(48);
            directoryEnd = at;
        }
        if (disk != 0 || directoryDisk != 0) throw new Failure(Failure.SPLIT, null);
        /* A self-extractor's program before the archive shifts every offset. */
        long shift = directoryEnd - (offset + size);
        if (shift < 0 || size > 64 << 20 || count > size / 46) throw notZip();
        ByteBuffer d = read(offset + shift, (int) size);
        List<Entry> list = new ArrayList<>((int) count);
        int p = 0;
        for (long i = 0; i < count; ++i) {
            if (p + 46 > d.limit() || d.getInt(p) != 0x02014b50) throw notZip();
            int flags = d.getShort(p + 8) & 0xFFFF, method = d.getShort(p + 10) & 0xFFFF;
            long time = dosTime(d.getShort(p + 14) & 0xFFFF, d.getShort(p + 12) & 0xFFFF);
            long crc = d.getInt(p + 16) & 0xFFFFFFFFL;
            long packed = d.getInt(p + 20) & 0xFFFFFFFFL, full = d.getInt(p + 24) & 0xFFFFFFFFL;
            int nameLength = d.getShort(p + 28) & 0xFFFF, extraLength = d.getShort(p + 30) & 0xFFFF;
            int commentLength = d.getShort(p + 32) & 0xFFFF;
            long startDisk = d.getShort(p + 34) & 0xFFFF, header = d.getInt(p + 42) & 0xFFFFFFFFL;
            int nameAt = p + 46, extraAt = nameAt + nameLength, extraEnd = extraAt + extraLength;
            int next = extraEnd + commentLength;
            if (next > d.limit()) throw notZip();
            byte[] raw = new byte[nameLength];
            d.position(nameAt);
            d.get(raw);
            String unicode = null;
            for (int e = extraAt; e + 4 <= extraEnd;) {
                int id = d.getShort(e) & 0xFFFF, n = d.getShort(e + 2) & 0xFFFF, v = e + 4;
                if (v + n > extraEnd) break;
                if (id == 0x0001) {
                    /* ZIP64: the values whose 32 bits are all ones, in this order. */
                    int q = v, qEnd = v + n;
                    if (full == 0xFFFFFFFFL && q + 8 <= qEnd) { full = d.getLong(q); q += 8; }
                    if (packed == 0xFFFFFFFFL && q + 8 <= qEnd) { packed = d.getLong(q); q += 8; }
                    if (header == 0xFFFFFFFFL && q + 8 <= qEnd) { header = d.getLong(q); q += 8; }
                    if (startDisk == 0xFFFF && q + 4 <= qEnd) startDisk = d.getInt(q) & 0xFFFFFFFFL;
                } else if (id == 0x5455 && n >= 5 && (d.get(v) & 1) != 0) {
                    /* Extended timestamp: modification time in UTC seconds. */
                    time = (d.getInt(v + 1) & 0xFFFFFFFFL) * 1000;
                } else if (id == 0x000A && n >= 32 && (d.getShort(v + 4) & 0xFFFF) == 1 && (d.getShort(v + 6) & 0xFFFF) >= 24) {
                    /* NTFS times (7-ModZip, WinRAR): 100 ns since 1601. */
                    long ntfs = d.getLong(v + 8);
                    if (ntfs > 116444736000000000L) time = (ntfs - 116444736000000000L) / 10000;
                } else if (id == 0x7075 && n > 5 && d.get(v) == 1) {
                    /* Info-ZIP's UTF-8 name, valid while it matches the name's CRC. */
                    CRC32 c = new CRC32();
                    c.update(raw);
                    if ((d.getInt(v + 1) & 0xFFFFFFFFL) == c.getValue()) {
                        byte[] u = new byte[n - 5];
                        d.position(v + 5);
                        d.get(u);
                        unicode = new String(u, StandardCharsets.UTF_8);
                    }
                }
                e = v + n;
            }
            if (startDisk != 0) throw new Failure(Failure.SPLIT, null);
            if (packed < 0 || full < 0 || header < 0) throw notZip();
            String name = unicode != null ? unicode : decode(raw, (flags & 0x800) != 0, d.get(p + 5) & 0xFF);
            list.add(new Entry(name, method, flags, crc, packed, full, header + shift, time));
            p = next;
        }
        return Collections.unmodifiableList(list);
    }

    /* Names without the UTF-8 flag: Info-ZIP on Linux and macOS's Archive
     * Utility write UTF-8 all the same, Windows its OEM code page: 866 on the
     * Russian systems the supported game comes from, 437 on most others. */
    private static final Charset DOS = dosCharset();

    private static Charset dosCharset() {
        try {
            return Charset.forName("IBM437");
        } catch (RuntimeException e) {
            return StandardCharsets.ISO_8859_1;
        }
    }

    /** host: the "made by" system; Windows archivers (MS-DOS/FAT 0, NTFS 11, VFAT 14) write the OEM
     *  code page, where Cyrillic CP866 bytes can also happen to form valid UTF-8. */
    static String decode(byte[] raw, boolean utf8, int host) {
        if (utf8) return new String(raw, StandardCharsets.UTF_8);
        String cyrillic = cp866(raw);
        if (cyrillic != null && (host == 0 || host == 11 || host == 14)) return cyrillic;
        try {
            return StandardCharsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(raw)).toString();
        } catch (CharacterCodingException e) {
            // Some Windows repackers write ANSI CP1251 instead of the usual OEM CP866.
            // Prefer it only for a run of Cyrillic bytes incompatible with CP866 letters.
            if (cyrillic == null && (host == 0 || host == 11 || host == 14)) {
                int run = 0;
                for (byte b : raw) {
                    int c = b & 255;
                    run = c >= 0xC0 ? run + 1 : 0;
                    if (run >= 3) try { return new String(raw, Charset.forName("windows-1251")); }
                    catch (RuntimeException unavailable) { break; }
                }
            }
            return cyrillic != null ? cyrillic : new String(raw, DOS);
        }
    }

    /** A name whose every byte above ASCII is a CP866 letter (А–я, Ё/ё, Є/є, Ї/ї, Ў/ў), else null. */
    static String cp866(byte[] raw) {
        StringBuilder out = new StringBuilder(raw.length);
        for (byte b : raw) {
            int c = b & 0xFF;
            if (c < 0x80) out.append((char) c);
            else if (c <= 0xAF) out.append((char) (0x0410 + c - 0x80));
            else if (c >= 0xE0 && c <= 0xEF) out.append((char) (0x0440 + c - 0xE0));
            else if (c >= 0xF0 && c <= 0xF7) out.append("ЁёЄєЇїЎў".charAt(c - 0xF0));
            else return null;
        }
        return out.toString();
    }

    /** An MS-DOS date and time (local time, two-second steps) in ms since 1970; 0 if invalid. */
    static long dosTime(int date, int time) {
        int year = 1980 + (date >> 9), month = (date >> 5) & 15, day = date & 31;
        int hour = time >> 11, minute = (time >> 5) & 63, second = (time & 31) * 2;
        if (month < 1 || month > 12 || day < 1 || hour > 23 || minute > 59 || second > 59) return 0;
        java.util.Calendar calendar = new java.util.GregorianCalendar(year, month - 1, day, hour, minute, second);
        return calendar.getTimeInMillis();
    }

    static String methodName(int method) {
        switch (method) {
        case STORED: return "Stored";
        case DEFLATE: return "Deflate";
        case DEFLATE64: return "Deflate64";
        case 12: return "BZip2";
        case 14: return "LZMA";
        case 93: return "Zstandard";
        case 95: return "XZ";
        case 98: return "PPMd";
        case 99: return "AES";
        default: return "#" + method;
        }
    }

    static boolean supported(int method) { return method == STORED || method == DEFLATE || method == DEFLATE64; }

    long length() { return length; }

    /** Where the entry's packed bytes start: past its local header, whose name and extra field
     *  may differ in length from the central directory's. */
    long dataOffset(Entry e) throws IOException {
        ByteBuffer h = read(e.header, 30);
        if (h.getInt(0) != 0x04034b50) throw new Failure(Failure.CORRUPT, e.name);
        long data = e.header + 30 + (h.getShort(26) & 0xFFFF) + (h.getShort(28) & 0xFFFF);
        if (data + e.packedSize > length) throw new Failure(Failure.CORRUPT, e.name);
        return data;
    }

    /** The entry's bytes as they were before packing (the caller checks the CRC). */
    InputStream open(Entry e) throws IOException {
        if (e.encrypted()) throw new Failure(Failure.ENCRYPTED, e.name);
        if (!supported(e.method)) throw new Failure(Failure.METHOD, methodName(e.method));
        long data = dataOffset(e);
        InputStream packed = new Range(data, e.packedSize);
        if (e.method == STORED) {
            if (e.packedSize != e.size) throw new Failure(Failure.CORRUPT, e.name);
            return packed;
        }
        return e.method == DEFLATE ? new Inflating(packed) : new Deflate64(packed, true);
    }

    /** Bytes [at, at + n) of the archive, read where they are (no shared position). */
    private final class Range extends InputStream {
        private long at;
        private final long end;

        Range(long at, long n) {
            this.at = at;
            end = at + n;
        }

        @Override public int read() throws IOException {
            byte[] one = new byte[1];
            return read(one, 0, 1) < 0 ? -1 : one[0] & 0xFF;
        }

        @Override public int read(byte[] b, int off, int len) throws IOException {
            if (len == 0) return 0;
            if (at >= end) return -1;
            int n = channel.read(ByteBuffer.wrap(b, off, (int) Math.min(len, end - at)), at);
            if (n < 0) throw new EOFException();
            at += n;
            return n;
        }
    }

    /** Deflate through the platform's zlib. */
    private static final class Inflating extends InputStream {
        private final InputStream in;
        private final Inflater inflater = new Inflater(true);
        private final byte[] buffer = new byte[1 << 16];
        private boolean padded;

        Inflating(InputStream in) { this.in = in; }

        @Override public int read() throws IOException {
            byte[] one = new byte[1];
            return read(one, 0, 1) < 0 ? -1 : one[0] & 0xFF;
        }

        @Override public int read(byte[] b, int off, int len) throws IOException {
            if (len == 0) return 0;
            try {
                for (;;) {
                    int n = inflater.inflate(b, off, len);
                    if (n > 0) return n;
                    if (inflater.finished()) return -1;
                    if (inflater.needsDictionary()) throw new IOException("a preset dictionary");
                    if (!inflater.needsInput()) continue;
                    int r = in.read(buffer, 0, buffer.length);
                    if (r > 0) {
                        inflater.setInput(buffer, 0, r);
                    } else if (!padded) {
                        /* zlib wants a byte past raw deflate data to see its end. */
                        padded = true;
                        inflater.setInput(new byte[1], 0, 1);
                    } else {
                        throw new EOFException("the packed data ends early");
                    }
                }
            } catch (DataFormatException x) {
                throw new IOException(x.getMessage());
            }
        }

        @Override public void close() { inflater.end(); }
    }
}
