package org.painkiller.port;

import java.io.*;
import java.nio.file.*;
import java.nio.file.attribute.FileTime;
import java.util.*;

/** Fresh preparation decisions must repair even a cache hit with unchanged size and mtime. */
public final class ExecutableRecheckTest {
    static void check(boolean value,String what) { if (!value) throw new AssertionError(what); }
    static ExecutableCheck.Result inspect(Path game,ExecutableCheck.Cache cache) {
        return ExecutableCheck.check(game.toFile(),null,null,null,cache,false);
    }
    public static void main(String[] args) throws Exception {
        String scenario=args[0];
        Path root=Files.createTempDirectory("pk-executable-recheck-"),game=root.resolve("game"),bin=Files.createDirectories(game.resolve("Bin"));
        try {
            for (String name:ExecutableCheck.NAMES)
                Files.copy(Paths.get("original/bin",name),bin.resolve(name));
            File images=root.resolve("images").toFile();
            Path engine=bin.resolve("Engine.dll");
            byte[] reference=Files.readAllBytes(engine),variant=reference.clone(); variant[0x3e8fff]^=1;
            if (scenario.startsWith("stale-")) {
                boolean restored=scenario.equals("stale-to-reference");
                Files.write(engine,restored ? variant : reference);
                FileTime time=Files.getLastModifiedTime(engine);
                File cacheFile=root.resolve("digests").toFile();
                ExecutableCheck.Cache cache=new ExecutableCheck.Cache(cacheFile);
                ExecutableCheck.Result first=inspect(game,cache); cache.save();
                Set<String> accepted=new HashSet<>();
                for (ExecutableCheck.Finding finding:first.unsupported) accepted.add(finding.key());
                Files.write(engine,restored ? reference : variant); Files.setLastModifiedTime(engine,time);
                cache=new ExecutableCheck.Cache(cacheFile);
                ExecutableCheck.Result stale=inspect(game,cache); stale.accept(accepted);
                check(cache.hits==2 && cache.reads==0,"fixture must hit a stale same-size/same-mtime digest");
                check(stale.hasUnsupportedBase()==restored,"cached verdict before preparation");
                File prepared=ExecutableImages.prepare(game.toFile(),images,null,null,null,stale);
                if (restored) {
                    check(prepared==null && !stale.hasUnsupportedBase() && !stale.showDialog()
                        && stale.verdict().equals("reference"),"fresh reference must use strict path without refusal or warning");
                } else {
                    check(prepared!=null && stale.hasUnsupportedBase() && stale.showDialog() && !stale.suppressed,
                        "fresh compatible variant must enter preparation and warning flow");
                    check(stale.pending().size()==1 && stale.pending().get(0).name.equals("Engine.dll"),"fresh finding is named");
                    check(Arrays.equals(variant,Files.readAllBytes(new File(prepared,"Engine.dll").toPath())),"fresh bytes prepared");
                }
                cache=new ExecutableCheck.Cache(cacheFile);
                ExecutableCheck.Result next=inspect(game,cache);
                check(next.hasUnsupportedBase()!=restored && cache.reads==1,"stale cache entry is invalidated on disk");
                cache.save(); cache=new ExecutableCheck.Cache(cacheFile); next=inspect(game,cache);
                check(cache.hits==2 && next.hasUnsupportedBase()!=restored,"next start caches the corrected identity");
            } else if (scenario.equals("cleanup-reference")) {
                Files.write(images.toPath(),new byte[]{7}); // Deterministic cache cleanup failure on Windows and Unix.
                ExecutableCheck.Result result=inspect(game,new ExecutableCheck.Cache(null));
                final boolean[] logged={false};
                java.util.logging.Logger logger=java.util.logging.Logger.getLogger("painkiller");
                java.util.logging.Handler handler=new java.util.logging.Handler() {
                    public void publish(java.util.logging.LogRecord record) {
                        if (record.getMessage().contains("unused image cache cleanup")) logged[0]=true;
                    }
                    public void flush() {}
                    public void close() {}
                };
                logger.addHandler(handler);
                try {
                    check(ExecutableImages.prepare(game.toFile(),images,null,null,null,result)==null,
                        "unused cache cleanup cannot refuse reference start");
                } finally { logger.removeHandler(handler); }
                check(logged[0],"ignored cleanup failure is logged");
                check(images.isFile() && !result.showDialog(),"strict path does not need a usable prepared cache");
            } else if (scenario.equals("mod-unreadable")) {
                Files.write(engine,variant);
                Path mod=Files.createDirectories(root.resolve("mod/Bin")); Files.write(mod.resolve("Engine.dll"),new byte[]{3});
                ExecutableCheck.Cache cache=new ExecutableCheck.Cache(null) {
                    @Override String hash(File source,long offset,long size) throws IOException {
                        if (source.toPath().startsWith(mod)) throw new IOException("injected mod-only read failure");
                        return super.hash(source,offset,size);
                    }
                };
                ExecutableCheck.Result result=ExecutableCheck.check(game.toFile(),mod.getParent().toFile(),"Test mod",null,cache,false);
                check(result.unreadable==1 && result.hasUnsupportedBase(),"mod read error must not disable base overrides");
                File prepared=ExecutableImages.prepare(game.toFile(),images,null,null,null,result);
                check(prepared!=null && new File(prepared,"Engine.dll").isFile() && result.pending().size()==1,
                    "only compatible base variant is prepared and warned about");
            } else throw new AssertionError("unknown scenario "+scenario);
            System.out.println("PASS executable recheck: "+scenario);
        } finally {
            try (java.util.stream.Stream<Path> paths=Files.walk(root)) {
                for (Path path:(Iterable<Path>)paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
            }
        }
    }
}
