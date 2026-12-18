package io.github.qilin1066.msr;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, IMPORT_FOLDER = 3;
    private Button play, choose, chooseFolder, log;
    private boolean copying;
    // A build or import failed since the game last ran: its log (the build log) is the one to save.
    private boolean buildFailed;
    private TextView status;
    // The imported disc: a folder holding a CHD, or a GDI or CUE sheet with its tracks.
    static File discFile(Context c) {
        return DiscSet.image(DeviceBuild.importedImage(c, importDestination(c)));
    }
    private static File importDestination(Context c) {
        File dir = c.getExternalFilesDir(null);
        return new File(dir != null ? dir : c.getFilesDir(), "disc");
    }
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(this);
        title.setText("Metropolis Street Racer"); title.setTextSize(28);
        title.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(title);
        TextView notice = new TextView(this);
        notice.setText("Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3");
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText("Choose your own disc of Metropolis Street Racer: a CHD file, or a folder holding "
            + "its GDI or CUE file and the track files (a folder of their own: Android doesn't let an app "
            + "open Download itself). Then build the game on this device. The USA disc "
            + "is the one checked: another release is built unchecked and may stop early. "
            + "Connect a game controller to play.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            startActivityForResult(i, IMPORT);
        });
        chooseFolder = new Button(this); chooseFolder.setAllCaps(false);
        chooseFolder.setText("Choose a GDI or CUE folder"); view.addView(chooseFolder);
        chooseFolder.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT_FOLDER));
        play = new Button(this); play.setText("Play"); play.setAllCaps(false); view.addView(play);
        play.setOnClickListener(v -> {
            if (DeviceBuild.ready(this)) { buildFailed = false; startActivity(new Intent(this, GameActivity.class)); }
            else buildGame();
        });
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Build or start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logFile().getName()), EXPORT_LOG);
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    private void selfTest() {
        copying = true; update();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(this, value -> runOnUiThread(() -> status.setText(value)));
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(this).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (java.io.IOException ignored) {}
            String shown = result.trim();
            runOnUiThread(() -> { copying = false; update(); status.setText(shown); });
        }, "self-test").start();
    }
    private File logFile() {
        // After a failed build or import, the build log says why (with a game built before, the
        // game's own log was saved, which didn't).
        if (buildFailed && DeviceBuild.log(this).isFile()) return DeviceBuild.log(this);
        File game = new File(getFilesDir(), "qilin/msr/msr.log");
        return !DeviceBuild.installed(this) || game.isFile() && DeviceBuild.ready(this)
            ? game : DeviceBuild.log(this);
    }
    private void update() {
        choose.setEnabled(!copying); chooseFolder.setEnabled(!copying); log.setEnabled(!copying);
        if (copying) { play.setEnabled(false); return; }
        boolean supported = hasVulkan13();
        boolean imported = discFile(this).isFile();
        boolean ready = imported && DeviceBuild.ready(this);
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : ready ? "Ready to play" : imported ? "Ready to build your game" : "Choose your game to get started");
        choose.setText(discFile(this).isFile() ? "Change game (CHD file)" : "Choose game (CHD file)");
        play.setText(DeviceBuild.installed(this) && !ready ? "Build game" : "Play");
        play.setEnabled(supported && imported);
    }
    private void buildGame() {
        copying = true;
        update();
        new Thread(() -> {
            try {
                DeviceBuild.build(this, value -> runOnUiThread(() -> status.setText(value)));
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    copying = false;
                    buildFailed = true;
                    update();
                    message("Could not build the game", e.getMessage());
                });
            }
        }, "device-build").start();
    }
    private void message(String title, String text) {
        // A build or copy that ends after the player left the screen: no window to show it in
        // (showing it there crashed the app).
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        copying = true; update();
        status.setText(request == EXPORT_LOG ? "Exporting log…" : "Copying disc image…");
        new Thread(() -> {
            try {
                if (request == IMPORT_FOLDER) {
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", temporary -> {
                        DiscSet.copyFolder(getContentResolver(), uri, temporary, copied -> {
                            long mb = copied / (1024 * 1024);
                            runOnUiThread(() -> status.setText("Preparing your game… " + mb + " MB copied"));
                        });
                        if (DeviceBuild.installed(this)) DeviceBuild.checkDisc(this, DiscSet.image(temporary));
                    });
                } else if (request == IMPORT) {
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", folder -> {
                        if (!folder.mkdir()) throw new java.io.IOException("Cannot create the game folder.");
                        File temporary = new File(folder, "disc.chd");
                        try (InputStream in = getContentResolver().openInputStream(uri);
                             OutputStream out = new FileOutputStream(temporary)) {
                            if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                            byte[] buffer = new byte[1024 * 1024]; int n; long copied = 0, shown = -1;
                            while ((n = in.read(buffer)) != -1) {
                                out.write(buffer, 0, n); copied += n;
                                long mb = copied / (1024 * 1024);
                                if (mb / 8 != shown) {
                                    shown = mb / 8;
                                    runOnUiThread(() -> status.setText("Preparing your game… " + mb + " MB copied"));
                                }
                            }
                        }
                        byte[] magic = new byte[8];
                        try (InputStream head = new FileInputStream(temporary)) {
                            if (head.read(magic) != 8 || !new String(magic, java.nio.charset.StandardCharsets.US_ASCII).equals("MComprHD"))
                                throw new java.io.IOException("That file isn't a CHD disc image. For a GDI or CUE disc, "
                                    + "use \"Choose a GDI or CUE folder\" and pick the folder holding it and its track files.");
                        }
                        if (DeviceBuild.installed(this)) DeviceBuild.checkDisc(this, temporary);
                    });
                } else if (request == EXPORT_LOG) {
                    try (InputStream in = new FileInputStream(logFile());
                         OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                }
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                String title = request == EXPORT_LOG ? "Could not save the log" : "Could not use this disc";
                String text = e.getMessage() != null ? e.getMessage() : e.toString();
                runOnUiThread(() -> {
                    copying = false;
                    if (request != EXPORT_LOG) buildFailed = true;
                    update();
                    message(title, text + (request == EXPORT_LOG ? "" : "\n\n\"Save troubleshooting log\" saves the details."));
                });
            }
        }, "disc-copy").start();
    }
}
