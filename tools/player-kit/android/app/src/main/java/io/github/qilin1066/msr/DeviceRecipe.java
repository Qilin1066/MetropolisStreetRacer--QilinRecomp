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
        DeviceBuild.run(context, work, "Disc check", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "identify", disc.getPath(), "--json", "--build", "Metropolis Street Racer (USA)"));
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        Path extract = Files.createDirectory(stage.resolve("disc"));
        String qilin = DeviceBuild.tool(context, "qilin_lift").getPath();
        DeviceBuild.run(context, stage, "Disc extraction", List.of(qilin,
            "extract", disc.getPath(), "--file", "MSR.BIN", "--file", "SOUND/MANATEE.DRV", "--out", extract.toString()));
        String program = extract.resolve("MSR.BIN").toString();
        // --unchecked, as the desktop launcher's steps (tools/game.conf): another release, which the
        // disc check takes as unchecked; the known build ignores it.
        DeviceBuild.run(context, stage, "Game recompiler", List.of(qilin, "lift", program, "--out", output.toString(), "--unchecked"));
        DeviceBuild.run(context, stage, "Audio recompiler", List.of(qilin, "armlift", extract.resolve("SOUND/MANATEE.DRV").toString(), "--out", output.toString()));
    }
}
