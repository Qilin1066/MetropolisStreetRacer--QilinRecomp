package io.github.qilin1066.msr;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// The launcher's saves zip (SaveArchive.java), exported and imported, on a desktop JVM
// (check-java.sh runs it).
public final class SaveArchiveTest {
    private static int failures;
    private static void check(boolean ok, String what) {
        System.out.println((ok ? "ok " : "FAIL ") + what);
        if (!ok) ++failures;
    }
    private static void put(Path file, String text) throws IOException {
        Files.createDirectories(file.getParent());
        Files.write(file, text.getBytes(StandardCharsets.UTF_8));
    }
    private static String read(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }
    private static byte[] zip(String... namesAndTexts) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            for (int i = 0; i < namesAndTexts.length; i += 2) {
                zip.putNextEntry(new ZipEntry(namesAndTexts[i]));
                zip.write(namesAndTexts[i + 1].getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        return bytes.toByteArray();
    }
    private static boolean refused(byte[] archive, Path root) {
        try {
            SaveArchive.restore(new ByteArrayInputStream(archive), root);
            return false;
        } catch (IOException e) {
            return true;
        }
    }
    public static void main(String[] args) throws Exception {
        Path phone = Files.createTempDirectory("saves-phone"), other = Files.createTempDirectory("saves-other");
        put(phone.resolve("qilin/msr/memory_card_a1.bin"), "career");
        put(phone.resolve("qilin/msr/flash.bin"), "flash");
        put(phone.resolve("qilin/msr/msr.ini"), "touch=1");
        put(phone.resolve("qilin/msr/msr.log"), "log");
        put(phone.resolve("qilin/msr/pipelines.cache"), "cache");
        put(phone.resolve("qilin/msr/captures/shot.png"), "png");
        ByteArrayOutputStream exported = new ByteArrayOutputStream();
        SaveArchive.write(phone.resolve("qilin").toFile(), exported);

        // Another phone with an older save and a file the zip doesn't hold.
        put(other.resolve("qilin/msr/memory_card_a1.bin"), "older");
        put(other.resolve("qilin/msr/keep.txt"), "kept");
        int restored = SaveArchive.restore(new ByteArrayInputStream(exported.toByteArray()), other);
        check(restored == 3, "the card, flash memory and settings restored: " + restored);
        check(read(other.resolve("qilin/msr/memory_card_a1.bin")).equals("career"), "a save replaces the older one");
        check(read(other.resolve("qilin/msr/flash.bin")).equals("flash"), "flash memory comes too");
        check(read(other.resolve("qilin/msr/keep.txt")).equals("kept"), "a file the zip doesn't hold is kept");
        check(!Files.exists(other.resolve("qilin/msr/msr.log")) && !Files.exists(other.resolve("qilin/msr/pipelines.cache"))
              && !Files.exists(other.resolve("qilin/msr/captures")), "logs, the pipeline cache and captures are never exported");
        check(!Files.exists(other.resolve("qilin.restoring")), "no staging folder left behind");

        // Anything but an export of this app's is refused, and changes nothing.
        check(refused(zip("../evil.so", "x"), other) && !Files.exists(other.getParent().resolve("evil.so")), "a path out of the folder is refused");
        check(refused(zip("qilin/../../evil", "x"), other), "a path that climbs out of qilin/ is refused");
        check(refused(zip("lib/libmain.so", "x"), other), "a file outside qilin/ is refused");
        check(refused(zip("qilin/msr/memory_card_a1.bin", "new", "other/x", "y"), other)
              && read(other.resolve("qilin/msr/memory_card_a1.bin")).equals("career"), "a refused zip leaves the saves as they were");
        check(refused(zip(), other), "an empty zip is refused");
        check(refused("not a zip".getBytes(StandardCharsets.UTF_8), other), "a file that isn't a zip is refused");
        // Cut off anywhere before its list of files: also exactly between two files, where no file is cut (WholeZip).
        byte[] whole = zip("qilin/msr/a.bin", "new a", "qilin/msr/b.bin", "new b");
        int list = new String(whole, StandardCharsets.ISO_8859_1).indexOf("PK\1\2"), taken = 0;
        Path cut = other.resolve("cut");
        for (int size = 1; size <= list; ++size) if (!refused(java.util.Arrays.copyOf(whole, size), cut)) ++taken;
        check(taken == 0 && !Files.exists(cut.resolve("qilin/msr/a.bin")), "a zip cut off anywhere is refused, and nothing changed (" + taken + " taken)");
        check(!refused(whole, cut) && read(cut.resolve("qilin/msr/b.bin")).equals("new b"), "... and the whole one restored");
        byte[] odd = zip("qilin/msr/\u00e9.bin", "x");
        for (int i = 0; i < odd.length; ++i) if (odd[i] == (byte) 0xC3 || odd[i] == (byte) 0xA9) odd[i] = (byte) 0xFF;
        check(refused(odd, cut), "a name in no encoding it knows is refused, not an unexpected error");
        put(cut.resolve("qilin/msr/file"), "y");
        check(refused(zip("qilin/msr/a.bin", "half", "qilin/msr/new.bin", "n", "qilin/msr/file/x", "z"), cut) && read(cut.resolve("qilin/msr/a.bin")).equals("new a")
              && !Files.exists(cut.resolve("qilin/msr/new.bin")) && read(cut.resolve("qilin/msr/file")).equals("y") && !Files.exists(cut.resolve("qilin.replaced")),
              "a restore that fails half way puts everything back");
        check(SaveArchive.target(other, "qilin") == null && SaveArchive.target(other, "qilin/a\\b") == null
              && SaveArchive.target(other, "qilin//a") == null && SaveArchive.target(other, "qilin/a/") == null,
              "the folder itself, backslashes and empty parts have no target");
        check(SaveArchive.leftOut("qilin/msr/x.log") && SaveArchive.leftOut("qilin/msr/captures/a.png")
              && !SaveArchive.leftOut("qilin/msr/memory_card_a1.bin"), "a log or capture in a zip is skipped, not restored");
        check(SaveArchive.restore(new ByteArrayInputStream(zip("qilin/b/save.bin", "s", "qilin/b/b.log", "l")), other) == 1
              && !Files.exists(other.resolve("qilin/b/b.log")), "a zip with a log restores the rest");
        if (failures != 0) throw new AssertionError(failures + " save archive checks failed");
    }
}
