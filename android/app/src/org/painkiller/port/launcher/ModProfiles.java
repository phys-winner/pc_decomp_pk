package org.painkiller.port.launcher;

import java.io.*;
import java.nio.file.*;
import java.util.*;

/** A tiny identity record lives with kept saves, independently of the removed payload. */
final class ModProfiles {
    private static String key(String name) {
        return name.replaceFirst("(?i)\\.(zip|7z|rar)$", "").trim().toLowerCase(Locale.ROOT);
    }
    static void keep(File storage, String id, String title, String source) throws IOException {
        File profile = new File(storage, "mod_" + id);
        Files.createDirectories(profile.toPath());
        Properties record = new Properties(); record.setProperty("title", title); record.setProperty("source", source);
        Path stage = Files.createTempFile(profile.toPath(), ".identity-", ".part");
        try {
            try (FileOutputStream out = new FileOutputStream(stage.toFile())) { record.store(out, "Kept mod profile"); out.getFD().sync(); }
            Files.move(stage, new File(profile, ".mod-profile").toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally { Files.deleteIfExists(stage); }
    }
    static List<String> find(File storage, String source) throws IOException {
        List<String> ids = new ArrayList<>();
        File[] children = storage.listFiles();
        if (children == null) return ids;
        Arrays.sort(children, Comparator.comparing(File::getName));
        for (File folder : children) {
            String name = folder.getName();
            if (!name.matches("mod_[a-z0-9]{20}") || Files.isSymbolicLink(folder.toPath())) continue;
            String id = name.substring(4);
            if (new File(storage, "mods/" + id).exists()) continue;
            File file = new File(folder, ".mod-profile");
            if (!file.isFile() || file.length() > 65536 || Files.isSymbolicLink(file.toPath())) continue;
            Properties record = new Properties();
            try (InputStream in = new FileInputStream(file)) { record.load(in); }
            catch (IOException | IllegalArgumentException ignored) { continue; }
            if (key(source).equals(key(record.getProperty("source", "")))
                || key(source).equals(key(record.getProperty("title", "")))) ids.add(id);
        }
        return ids;
    }
}
