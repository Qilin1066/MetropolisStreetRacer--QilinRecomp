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
    private static final int IMPORT = 1, EXPORT_LOG = 2, IMPORT_FOLDER = 3, BACK_UP = 4, RESTORE = 5;
    private Button play, choose, chooseFolder, log, backUp, restore;
    private boolean copying;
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
            if (DeviceBuild.ready(this)) {
                if (hasController()) startGame();
                else new AlertDialog.Builder(this).setTitle("No controller connected")
                    .setMessage("The game is played with a game controller (or a keyboard): there are no touch "
                        + "controls. Connect one by Bluetooth or USB first.")
                    .setPositiveButton("Play anyway", (dialog, which) -> startGame())
                    .setNegativeButton("Cancel", null).show();
            }
            else buildGame();
        });
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (logFiles().isEmpty()) { message("No log yet", "Build or start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "msr-troubleshooting.log"), EXPORT_LOG);
        });
        backUp = new Button(this); backUp.setText("Back up saves"); backUp.setAllCaps(false); view.addView(backUp);
        backUp.setOnClickListener(v -> {
            if (!saveFolder().isDirectory()) { message("No saves yet", "Start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "msr-saves.zip"), BACK_UP);
        });
        restore = new Button(this); restore.setText("Restore saves"); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> new AlertDialog.Builder(this).setTitle("Restore saves")
            .setMessage("Replace this device's saves and settings with those in a zip made by \"Back up saves\"?")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Choose zip", (dialog, which) -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .setType("*/*").addCategory(Intent.CATEGORY_OPENABLE), RESTORE)).show());
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    // What a backup holds (SaveArchive leaves some of it out), and the saves a restore replaced, for its Undo.
    private File saveFolder() { return new File(getFilesDir(), "qilin"); }
    private File replacedSaves() { return new File(getFilesDir(), "saves-before-restore.zip"); }
    private void restored() {
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle("Saves restored").setMessage("The game uses them the next time it starts.")
            .setPositiveButton("OK", null).setNegativeButton("Undo", (dialog, which) -> {
                try (InputStream in = new FileInputStream(replacedSaves())) {
                    SaveArchive.restore(in, getFilesDir().toPath());
                    message("Undone", "The saves from before are back.");
                } catch (java.io.IOException e) {
                    message("Could not undo", Report.describe(e));
                }
            }).show();
    }
    // "Restore and restart" in the game's menu ends the game's process after writing this file
    // (dreamcast/src/save_history.cpp): the game is opened again when this screen is back in front.
    private boolean restartGame() {
        File marker = new File(getFilesDir(), "restart-game");
        if (!marker.isFile() || !marker.delete() || copying || !hasVulkan13()
            || !discFile(this).isFile() || !DeviceBuild.ready(this)) return false;
        startGame();
        return true;
    }
    private void startGame() {
        // Once: a second tap before the game's screen came up started a second game activity,
        // which SDL refuses by ending the process, the first game with it.
        play.setEnabled(false);
        startActivity(new Intent(this, GameActivity.class));
    }
    // A game controller, or a full keyboard, connected now.
    private static boolean hasController() {
        for (int id : android.view.InputDevice.getDeviceIds()) {
            android.view.InputDevice device = android.view.InputDevice.getDevice(id);
            if (device == null || device.isVirtual()) continue;
            int sources = device.getSources();
            if ((sources & android.view.InputDevice.SOURCE_GAMEPAD) == android.view.InputDevice.SOURCE_GAMEPAD
                || (sources & android.view.InputDevice.SOURCE_JOYSTICK) == android.view.InputDevice.SOURCE_JOYSTICK
                || device.getKeyboardType() == android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC) return true;
        }
        return false;
    }
    // Back from the game (or from elsewhere): Play again, and what's there now.
    @Override protected void onResume() {
        super.onResume();
        if (!restartGame()) update();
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
    // Every log there is, in one file: the game's, the run's before (msr.log starts afresh each
    // run, so after a crash the player's next try moved the real error there) and the build's.
    // One of them alone was saved before, and whichever it was, the cause was often in another.
    private java.util.List<File> logFiles() {
        java.util.List<File> found = new java.util.ArrayList<>();
        File folder = new File(getFilesDir(), "qilin/msr");
        for (File f : new File[] { new File(folder, "msr.log"), new File(folder, "msr.old.log"), DeviceBuild.log(this) })
            if (f.isFile()) found.add(f);
        return found;
    }
    private void update() {
        choose.setEnabled(!copying); chooseFolder.setEnabled(!copying); log.setEnabled(!copying);
        backUp.setEnabled(!copying); restore.setEnabled(!copying);
        // The screen stays on while a copy or a build runs (minutes): the screen going off sent the
        // app to the background, where Android may stop it part way.
        if (copying) getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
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
                // The failed step's own error from the build log, not only "... failed (1). See the build log."
                String text = Report.describe(e) + Report.lastLines(DeviceBuild.log(this), 8);
                runOnUiThread(() -> {
                    copying = false;
                    update();
                    message("Could not build the game", text);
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
    // The disc imported before, as an import (under its lock) sees it: kept until the new copy
    // is complete, unless it alone stands in the way of the new one (DiscSet.requireSpace).
    private File previousDisc() {
        return DeviceBuild.importedImage(this, importDestination(this));
    }
    // The size of a chosen document, or -1 if its provider doesn't say.
    private long documentSize(Uri uri) {
        try (android.database.Cursor c = getContentResolver().query(uri,
                new String[] { android.provider.OpenableColumns.SIZE }, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getLong(0);
        } catch (RuntimeException e) {
            android.util.Log.w("QilinImport", "Cannot read the chosen file's size", e);
        }
        return -1;
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        copying = true; update();
        status.setText(request == EXPORT_LOG ? "Exporting log…" : request == BACK_UP ? "Backing up saves…"
            : request == RESTORE ? "Restoring saves…" : "Copying disc image…");
        new Thread(() -> {
            try {
                if (request == IMPORT_FOLDER) {
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", temporary -> {
                        DiscSet.copyFolder(getContentResolver(), uri, temporary, previousDisc(), copied -> {
                            long mb = copied / (1024 * 1024);
                            runOnUiThread(() -> status.setText("Preparing your game… " + mb + " MB copied"));
                        });
                        if (DeviceBuild.installed(this)) DeviceBuild.checkDisc(this, DiscSet.image(temporary));
                    });
                } else if (request == IMPORT) {
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", folder -> {
                        File temporary = new File(folder, "disc.chd");
                        try (InputStream in = getContentResolver().openInputStream(uri)) {
                            if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                            // Its first bytes before the rest: another kind of file is refused at
                            // once, not after copying all of it (a gigabyte of .bin, say), and
                            // before any room is made for it.
                            byte[] magic = in.readNBytes(8);
                            if (!DiscSet.isChd(magic))
                                throw new java.io.IOException("That file isn't a CHD disc image. For a GDI or CUE disc, "
                                    + "use \"Choose a GDI or CUE folder\" and pick the folder holding it and its track files.");
                            DiscSet.requireSpace(folder, documentSize(uri), previousDisc());
                            if (!folder.mkdir()) throw new java.io.IOException("Cannot create the game folder.");
                            copyChd(in, magic, temporary);
                        }
                        if (DeviceBuild.installed(this)) DeviceBuild.checkDisc(this, temporary);
                    });
                } else if (request == BACK_UP) {
                    try (OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the saves' file.");
                        SaveArchive.write(saveFolder(), out);
                    }
                } else if (request == RESTORE) {
                    try (OutputStream out = new FileOutputStream(replacedSaves())) { SaveArchive.write(saveFolder(), out); }
                    try (InputStream in = getContentResolver().openInputStream(uri)) {
                        if (in == null) throw new java.io.IOException("Cannot read the saves' file.");
                        SaveArchive.restore(in, getFilesDir().toPath());
                    }
                } else if (request == EXPORT_LOG) {
                    try (OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        for (File f : logFiles()) {
                            out.write(("==== " + f.getName() + " ====\n").getBytes(java.nio.charset.StandardCharsets.UTF_8));
                            try (InputStream in = new FileInputStream(f)) {
                                while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                            }
                            out.write('\n');
                        }
                    }
                }
                runOnUiThread(() -> { copying = false; update(); if (request == RESTORE) restored(); });
            } catch (Exception e) {
                String title = request == EXPORT_LOG ? "Could not save the log" : request == BACK_UP ? "Could not back up the saves"
                        : request == RESTORE ? "Could not restore the saves" : "Could not use this disc";
                String text = Report.describe(e);
                runOnUiThread(() -> {
                    copying = false;
                    update();
                    message(title, text + (request != IMPORT && request != IMPORT_FOLDER ? "" : "\n\n\"Save troubleshooting log\" saves the details."));
                });
            }
        }, "disc-copy").start();
    }
    // The rest of a chosen CHD file into target, after its first bytes (head), already read.
    private void copyChd(InputStream in, byte[] head, File target) throws java.io.IOException {
        try (OutputStream out = new FileOutputStream(target)) {
            out.write(head);
            byte[] buffer = new byte[1024 * 1024]; int n; long copied = head.length, shown = -1;
            while ((n = in.read(buffer)) != -1) {
                out.write(buffer, 0, n); copied += n;
                long mb = copied / (1024 * 1024);
                if (mb / 8 != shown) {
                    shown = mb / 8;
                    runOnUiThread(() -> status.setText("Preparing your game… " + mb + " MB copied"));
                }
            }
        }
    }
}
