package org.painkiller.port;

import java.io.*;
import java.nio.file.*;

/** Bounded, atomic initialization of the private effective config, before native launch. */
final class ModConfig {
    static final long LIMIT = 1024 * 1024;
    static synchronized void prepare(File game, File mod, File userdata) throws IOException {
        File bin = new File(userdata, "overlay/Bin");
        Files.createDirectories(bin.toPath());
        Path target = new File(bin, "config.ini").toPath();
        if (Files.exists(target)) {
            if (!Files.isRegularFile(target) || Files.size(target) > LIMIT) throw new IOException("Mod config size limit");
            return;
        }
        File source = new File(mod, "Bin/config.ini");
        if (!source.isFile()) source = new File(game, "Bin/config.ini");
        if (source.isFile() && source.length() > LIMIT) throw new IOException("Mod config size limit");
        Path stage = Files.createTempFile(bin.toPath(), ".config-", ".part");
        try {
            try (FileOutputStream out = new FileOutputStream(stage.toFile())) {
                if (source.isFile()) try (InputStream in = new FileInputStream(source)) {
                    byte[] buffer = new byte[16384]; long count = 0;
                    for (int n; (n = in.read(buffer)) != -1;) {
                        count += n;
                        if (count > LIMIT) throw new IOException("Mod config size limit");
                        out.write(buffer, 0, n);
                    }
                }
                out.getFD().sync();
            }
            Files.move(stage, target, StandardCopyOption.ATOMIC_MOVE);
        } finally { Files.deleteIfExists(stage); }
    }
}
