package io.github.qilin1066.msr;

import android.content.ContentResolver;
import android.content.Context;
import android.net.Uri;
import android.provider.DocumentsContract;
import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.stream.Stream;
import java.util.function.LongConsumer;
import java.util.function.ToLongFunction;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// A disc image the player chose: one CHD file, or a folder holding one GDI or CUE sheet with its
// track files, which are copied and nothing else in the folder.
final class DiscSet {
    private DiscSet() {}

    static final String[] SHEETS = { ".gdi", ".cue", ".chd" };

    static boolean isImage(String name) {
        String lower = name.toLowerCase(Locale.ROOT);
        for (String extension : SHEETS) if (lower.endsWith(extension)) return true;
        return false;
    }

    // A CHD file's first eight bytes ("MComprHD", MAME's compressed hunks of data).
    static boolean isChd(byte[] head) {
        return head.length >= 8 && new String(head, 0, 8, StandardCharsets.US_ASCII).equals("MComprHD");
    }

    // The disc in an imported folder: its one .gdi, .cue or .chd.
    static File image(File folder) {
        File[] files = folder.listFiles();
        if (files == null) return new File(folder, "missing");
        for (String extension : SHEETS)
            for (File file : files)
                if (file.isFile() && file.getName().toLowerCase(Locale.ROOT).endsWith(extension)) return file;
        return new File(folder, "missing");
    }

    // The track files a GDI or CUE sheet names.
    static List<String> tracks(InputStream sheet, boolean gdi) throws IOException {
        Set<String> names = new LinkedHashSet<>();
        Pattern cue = Pattern.compile("^\\s*FILE\\s+(?:\"([^\"]+)\"|(\\S+))", Pattern.CASE_INSENSITIVE);
        Pattern gdiLine = Pattern.compile("^\\s*\\d+\\s+\\d+\\s+\\d+\\s+\\d+\\s+(?:\"([^\"]+)\"|(\\S+))");
        BufferedReader reader = new BufferedReader(new InputStreamReader(sheet, StandardCharsets.UTF_8));
        boolean first = true;
        for (String line; (line = reader.readLine()) != null;) {
            // A sheet saved with a byte order mark (Windows' editors write one): not part of its
            // first line, whose FILE was otherwise missed, and track 1 with it (gdrom.cpp skips it).
            if (first && line.startsWith("\uFEFF")) line = line.substring(1);
            if (gdi && first) { first = false; continue; }  // the track count
            first = false;
            Matcher m = (gdi ? gdiLine : cue).matcher(line);
            if (!m.find()) continue;
            String name = m.group(1) != null ? m.group(1) : m.group(2);
            if (name.contains("/") || name.contains("\\") || name.equals("..") || name.equals("."))
                throw new IOException("The disc sheet names a track outside its folder: " + name);
            names.add(name);
        }
        if (names.isEmpty()) throw new IOException("The disc sheet names no track files.");
        return new ArrayList<>(names);
    }

    // Room for `bytes` more in `folder`, with some to spare, or an error that says how much is
    // needed. previous is the disc imported before, which the import keeps until the new copy is
    // complete: when only it is in the way, it goes first, as the player has chosen to replace
    // it (otherwise a phone with room for one copy, not two, could never change its disc).
    static void requireSpace(File folder, long bytes, File previous) throws IOException {
        requireSpace(folder, bytes, previous, File::getUsableSpace);
    }
    // `room`: how much is free where a folder is (DeviceBuild.freeSpace).
    static void requireSpace(File folder, long bytes, File previous, ToLongFunction<File> room) throws IOException {
        if (bytes <= 0) return;
        File existing = folder;
        while (existing != null && !existing.exists()) existing = existing.getParentFile();
        if (existing == null) return;
        long free = room.applyAsLong(existing);
        if (free <= 0) return;  // not known: the copy itself will say if the device fills up
        long replaced = previous != null && previous.exists() ? sizeOf(previous) : 0;
        String problem = spaceProblem(free, bytes, replaced);
        if (problem == null) return;
        if (!problem.isEmpty()) throw new IOException(problem);
        DeviceBuild.clearTree(previous.toPath());
    }

    // null if `bytes` fit in `free` with some to spare; "" if they fit once the previous disc's
    // copy (`replaced` bytes) is gone; otherwise the message.
    static String spaceProblem(long free, long bytes, long replaced) {
        long needed = bytes + (64L << 20);
        if (free >= needed) return null;
        if (replaced > 0 && free + replaced >= needed) return "";
        return "There isn't room for the disc on this device: it needs about " + megabytes(needed) + " MB, and "
            + megabytes(free + replaced) + " MB is free" + (replaced > 0 ? " (counting the copy of the disc it replaces)" : "")
            + ". Free some space, then try again.";
    }

    private static long megabytes(long bytes) { return (bytes + (1L << 20) - 1) >> 20; }

    private static long sizeOf(File folder) throws IOException {
        try (Stream<java.nio.file.Path> paths = Files.walk(folder.toPath())) {
            return paths.mapToLong(path -> path.toFile().isFile() ? path.toFile().length() : 0).sum();
        }
    }

    // The one entry of that name (exactly, or else without regard to case, as gdrom.cpp opens a
    // track); null if there's none; an error if more than one would do.
    static DocumentTree.Entry named(List<DocumentTree.Entry> files, String name) throws IOException {
        DocumentTree.Entry exact = null, folded = null;
        int exacts = 0, foldeds = 0;
        for (DocumentTree.Entry entry : files) {
            if (entry.name.equals(name)) { exact = entry; ++exacts; }
            else if (entry.name.equalsIgnoreCase(name)) { folded = entry; ++foldeds; }
        }
        if (exacts > 1 || exacts == 0 && foldeds > 1)
            throw new IOException("The folder has more than one file named " + name + ". Choose a folder with only this game's files.");
        return exact != null ? exact : folded;
    }

    // Copies the folder's disc into target (a new directory) and returns the bytes copied;
    // previous as requireSpace's.
    static long copyFolder(Context context, Uri tree, File target, File previous, LongConsumer progress) throws IOException {
        ContentResolver resolver = context.getContentResolver();
        String root = DocumentsContract.getTreeDocumentId(tree);
        // Leniently: only the disc's own files must be there once and copyable by name; anything
        // else in the folder (a cloud drive's duplicates, a name with a slash) is left alone.
        List<DocumentTree.Entry> files = new ArrayList<>();
        for (DocumentTree.Entry entry : DocumentTree.children(resolver, tree, root, true, true))
            if (!entry.folder) files.add(entry);
        List<DocumentTree.Entry> sheets = new ArrayList<>();
        for (DocumentTree.Entry entry : files) if (isImage(entry.name)) sheets.add(entry);
        if (sheets.isEmpty())
            throw new IOException("The folder has no .gdi, .cue or .chd disc image.");
        if (sheets.size() > 1)
            throw new IOException("The folder has more than one disc image. Choose a folder with only this game's files.");
        DocumentTree.Entry sheet = sheets.get(0);
        List<DocumentTree.Entry> copy = new ArrayList<>();
        copy.add(sheet);
        String name = sheet.name.toLowerCase(Locale.ROOT);
        if (!name.endsWith(".chd")) {
            try (InputStream in = open(resolver, tree, sheet)) {
                for (String track : tracks(in, name.endsWith(".gdi"))) {
                    DocumentTree.Entry file = named(files, track);
                    if (file == null) throw new IOException(sheet.name + " needs " + track + ", which isn't in the folder.");
                    // Once: a sheet naming a track twice in different case ("Track01.bin", then
                    // "TRACK01.BIN") copied it twice, and the second refused the import.
                    if (!copy.contains(file)) copy.add(file);
                }
            }
        }
        long total = 0;
        for (DocumentTree.Entry entry : copy) total += Math.max(entry.size, 0);
        requireSpace(target, total, previous, folder -> DeviceBuild.freeSpace(context, folder));
        DeviceBuild.makeRoom(context, target.getAbsoluteFile().getParentFile(), total);
        Files.createDirectory(target.toPath());
        byte[] buffer = new byte[1024 * 1024];
        long copied = 0;
        for (DocumentTree.Entry entry : copy) {
            try (InputStream in = open(resolver, tree, entry);
                 OutputStream out = Files.newOutputStream(new File(target, entry.name).toPath(),
                     StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                for (int n; (n = in.read(buffer)) != -1;) {
                    if (Thread.interrupted()) throw new java.io.InterruptedIOException("Stopped.");
                    out.write(buffer, 0, n);
                    long before = copied / (8 << 20);
                    copied += n;
                    if (copied / (8 << 20) != before) progress.accept(copied);
                }
            }
        }
        return copied;
    }

    private static InputStream open(ContentResolver resolver, Uri tree, DocumentTree.Entry entry) throws IOException {
        InputStream in = resolver.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, entry.id));
        if (in == null) throw new IOException("Cannot open " + entry.name + ".");
        return in;
    }
}
