package io.github.qilin1066.msr;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

final class DeviceRecipe {
    private DeviceRecipe() {}

    static File input(Context context) { return LauncherActivity.discFile(context); }
    static File identityFile(Context context) { return input(context); }
    static List<String> compilerFlags() { return List.of("-fno-fast-math", "-frounding-math"); }

    static void checkDisc(Context context, Path work, File disc) throws IOException, InterruptedException {
        try {
            DeviceBuild.run(context, work, "Disc check", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
                "identify", disc.getPath(), "--json", "--build", "Metropolis Street Racer (USA)"));
        } catch (IOException e) {
            // What identify said of the disc ("This disc isn't a version this download knows..."), not
            // "Disc check failed (3). See the build log.", which the player couldn't act on.
            String said = identifyMessage(DeviceBuild.log(context));
            if (said != null) throw new IOException(said, e);
            throw e;
        }
    }

    // The message of the last identify answer in the build log (its last 64 KB), or null.
    private static String identifyMessage(File log) {
        try (java.io.RandomAccessFile f = new java.io.RandomAccessFile(log, "r")) {
            long start = Math.max(0, f.length() - 65536);
            byte[] tail = new byte[(int) (f.length() - start)];
            f.seek(start);
            f.readFully(tail);
            String[] lines = new String(tail, java.nio.charset.StandardCharsets.UTF_8).split("\n");
            for (int i = lines.length - 1; i >= 0; --i) {
                String line = lines[i].trim();
                if (!line.startsWith("{\"ok\":")) continue;
                String message = new org.json.JSONObject(line).optString("message", "");
                return message.isEmpty() ? null : message;
            }
        } catch (IOException | org.json.JSONException ignored) {
            // No answer to show: the caller's own message stands.
        }
        return null;
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        Path extract = Files.createDirectory(stage.resolve("disc"));
        String qilin = DeviceBuild.tool(context, "qilin_lift").getPath();
        DeviceBuild.runAgain(context, stage, "Disc extraction", List.of(qilin,
            "extract", disc.getPath(), "--file", "MSR.BIN", "--file", "SOUND/MANATEE.DRV", "--out", extract.toString()), extract);
        String program = extract.resolve("MSR.BIN").toString();
        // --unchecked, as the desktop launcher's steps (tools/game.conf): another release, which the
        // disc check takes as unchecked; the known build ignores it.
        DeviceBuild.runAgain(context, stage, "Game recompiler", List.of(qilin, "lift", program, "--out", output.toString(), "--unchecked"), output);
        DeviceBuild.runAgain(context, stage, "Audio recompiler", List.of(qilin, "armlift", extract.resolve("SOUND/MANATEE.DRV").toString(), "--out", output.toString()), null);
    }
}
