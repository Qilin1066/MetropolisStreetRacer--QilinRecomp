package io.github.qilin1066.msr;

// The APK launcher's plain-Java parts, without a device (check-java.sh): the track files a disc
// sheet names (DiscSet.tracks), which file in the chosen folder is a track (DiscSet.named), the
// free-space check (DiscSet.requireSpace, spaceProblem), a CHD's header (DiscSet.isChd), how
// many files are compiled at once (DeviceBuild.compileWorkers) and the words of its messages (Report).
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;
public final class LauncherTextTest {
    static int failures;
    static void check(boolean ok, String what) { if (!ok) { System.out.println("FAIL " + what); ++failures; } }
    static List<String> tracks(String text, boolean gdi) throws IOException {
        return DiscSet.tracks(new ByteArrayInputStream(text.getBytes(StandardCharsets.UTF_8)), gdi);
    }
    public static void main(String[] a) throws Exception {
        String cue = "FILE \"Metropolis Street Racer (USA) (Track 1).bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n"
            + "FILE \"Metropolis Street Racer (USA) (Track 2).bin\" BINARY\r\n";
        List<String> cueTracks = List.of("Metropolis Street Racer (USA) (Track 1).bin", "Metropolis Street Racer (USA) (Track 2).bin");
        check(tracks(cue, false).equals(cueTracks), "plain cue");
        check(tracks("﻿" + cue, false).equals(cueTracks), "cue with BOM keeps track 1: " + tracks("﻿" + cue, false));
        String gdi = "3\n1 0 4 2352 track01.bin 0\n2 600 0 2352 \"track 02.raw\" 0\n3 45000 4 2352 track03.bin 0\n";
        check(tracks(gdi, true).equals(List.of("track01.bin", "track 02.raw", "track03.bin")), "gdi");
        check(tracks("﻿" + gdi, true).equals(List.of("track01.bin", "track 02.raw", "track03.bin")), "gdi with BOM");
        DocumentTree.Entry x = new DocumentTree.Entry("1", "Track01.bin", false, 10), y = new DocumentTree.Entry("2", "track01.bin", false, 10),
            z = new DocumentTree.Entry("3", "notes.txt", false, 1), z2 = new DocumentTree.Entry("4", "notes.txt", false, 1);
        check(DiscSet.named(List.of(x, z, z2), "Track01.bin") == x, "exact");
        check(DiscSet.named(List.of(x, z, z2), "TRACK01.BIN") == x, "folded");
        check(DiscSet.named(List.of(x, y), "Track01.bin") == x, "exact wins over a fold");
        check(DiscSet.named(List.of(z), "missing.bin") == null, "missing");
        // A sheet naming one track twice in different case: both names find the one file (copyFolder copies it once).
        check(tracks("FILE \"Track01.bin\" BINARY\nFILE \"TRACK01.BIN\" BINARY\n", false).size() == 2
            && DiscSet.named(List.of(x, z), "Track01.bin") == DiscSet.named(List.of(x, z), "TRACK01.BIN"), "one track named twice");
        try { DiscSet.named(List.of(x, y), "TRACK01.BIN"); check(false, "ambiguous fold refused"); } catch (IOException e) { System.out.println("refused: " + e.getMessage()); }
        try { DiscSet.named(List.of(z, z2), "notes.txt"); check(false, "duplicate refused"); } catch (IOException e) { System.out.println("refused: " + e.getMessage()); }
        final long mb = 1L << 20, gb = 1L << 30;
        check(DiscSet.spaceProblem(2 * gb, gb, 0) == null, "room for it");
        check(DiscSet.spaceProblem(2 * gb, gb, gb) == null, "room for both copies: the old one is kept");
        check("".equals(DiscSet.spaceProblem(gb, gb, gb)), "room once the old copy goes");
        String full = DiscSet.spaceProblem(500 * mb, gb, 0);
        check(full != null && full.contains("1088 MB") && full.contains("500 MB is free") && !full.contains("counting"), "no room: " + full);
        String fullReplacing = DiscSet.spaceProblem(200 * mb, gb, 300 * mb);
        check(fullReplacing != null && fullReplacing.contains("500 MB is free (counting"), "no room even without the old copy: " + fullReplacing);
        File here = new File(System.getProperty("java.io.tmpdir")).getAbsoluteFile();
        DiscSet.requireSpace(new File(here, "not/yet/made"), 1 << 20, null);
        File previous = Files.createTempDirectory("msr-previous").toFile();
        Files.write(new File(previous, "disc.chd").toPath(), new byte[4096]);
        try { DiscSet.requireSpace(here, Long.MAX_VALUE / 4, previous); check(false, "space refused"); } catch (IOException e) { System.out.println("refused: " + e.getMessage()); }
        check(new File(previous, "disc.chd").isFile(), "a refused import keeps the old copy");
        DiscSet.requireSpace(here, 1 << 20, previous);
        check(new File(previous, "disc.chd").isFile(), "an import with room keeps the old copy until it's complete");
        DeviceBuild.clearTree(previous.toPath());
        check(DiscSet.isChd("MComprHD\0\0\0|".getBytes(StandardCharsets.ISO_8859_1)), "chd header");
        check(!DiscSet.isChd("FILE \"a".getBytes(StandardCharsets.ISO_8859_1)), "a cue isn't a chd");
        check(!DiscSet.isChd(new byte[3]), "a short file isn't a chd");
        check(DeviceBuild.compileWorkers(8 * gb, gb / 2, 8, 40) == 4, "8 cores, 8 GB free: four at once");
        check(DeviceBuild.compileWorkers(3 * gb, gb / 2, 8, 40) == 1, "little memory: one");
        check(DeviceBuild.compileWorkers(4 * gb, gb / 2, 8, 40) == 2, "some memory: two");
        check(DeviceBuild.compileWorkers(16 * gb, gb / 2, 2, 40) == 1, "two cores: one");
        check(DeviceBuild.compileWorkers(0, 0, 8, 40) == 1, "nothing known: one");
        check(DeviceBuild.compileWorkers(16 * gb, gb / 2, 8, 2) == 2, "two files: two");
        check(DeviceBuild.killed(137) && !DeviceBuild.killed(1) && !DeviceBuild.killed(0), "a compiler ended by a signal is told from one that failed");
        check(Report.describe(new IOException("The folder has no disc.")).equals("The folder has no disc."), "describe message");
        check(Report.describe(new NullPointerException()).equals("NullPointerException"), "describe no message");
        File log = File.createTempFile("build", ".log");
        try (Writer w = new FileWriter(log, StandardCharsets.UTF_8)) { for (int i = 1; i <= 20; ++i) w.write("line " + i + "\n\n"); }
        String tail = Report.lastLines(log, 3);
        check(tail.endsWith("line 18\nline 19\nline 20") && tail.contains("The build log ends:"), "last lines: " + tail);
        try (Writer w = new FileWriter(log, StandardCharsets.UTF_8)) {
            for (int i = 1; i <= 20000; ++i) w.write("compiler line " + i + "\r\n");
        }
        tail = Report.lastLines(log, 2);
        check(tail.endsWith("compiler line 19999\ncompiler line 20000"), "last lines of a long log: " + tail);
        check(Report.lastLines(new File(log.getPath() + ".none"), 3).isEmpty(), "no log");
        log.delete();
        System.out.println(failures == 0 ? "ALL OK" : failures + " FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }
}
