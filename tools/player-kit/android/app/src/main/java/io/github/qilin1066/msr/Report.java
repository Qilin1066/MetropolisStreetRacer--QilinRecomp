package io.github.qilin1066.msr;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

// The words of the launcher's messages (LauncherActivity): plain Java, checked by
// tools/player-kit/android/check-java.sh without a device.
final class Report {
    private Report() {}

    // What went wrong, in words: the message, not the exception's class ("java.io.IOException: ..."),
    // and the class's own name only when there's no message at all.
    static String describe(Throwable e) {
        if (LostSource.is(e)) return LostSource.TEXT;
        String text = e.getMessage();
        return text != null && !text.isBlank() ? text : e.getClass().getSimpleName();
    }

    // The last lines of a log (the failed step's own error), for a message; empty if there are none.
    static String lastLines(File file, int count) {
        // Its last 64 KB (the log grows with each build), decoded leniently: a compiler's message
        // with a stray byte would fail a strict read.
        try (RandomAccessFile f = new RandomAccessFile(file, "r")) {
            long start = Math.max(0, f.length() - 65536);
            byte[] tail = new byte[(int) (f.length() - start)];
            f.seek(start);
            f.readFully(tail);
            String[] lines = new String(tail, StandardCharsets.UTF_8).split("\r?\n");
            List<String> kept = new ArrayList<>();
            for (int i = lines.length - 1; i >= 0 && kept.size() < count; --i)
                if (!lines[i].isBlank()) kept.add(0, lines[i]);
            return kept.isEmpty() ? "" : "\n\nThe build log ends:\n" + String.join("\n", kept);
        } catch (IOException | RuntimeException e) {
            return "";
        }
    }
}
