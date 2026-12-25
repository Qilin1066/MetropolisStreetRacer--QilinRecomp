package io.github.qilin1066.msr;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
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
    private static final int IMPORT = 1, EXPORT_LOG = 2, IMPORT_FOLDER = 3, BACK_UP = 4, RESTORE = 5, NOTIFICATIONS = 6;
    private Button play, choose, chooseFolder, log, backUp, restore, stop, remove;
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
        current = this;
        if (worker == null) {
            String[] cut = Durable.cutOff(underway(this));
            if (cut != null) { pendingTitle = cut[0]; pendingText = cut[1]; }
        }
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
            + "is the supported one: another release gives an experimental build and may stop early. "
            + "Connect a game controller to play.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
            pick(i, IMPORT);
        });
        chooseFolder = new Button(this); chooseFolder.setAllCaps(false);
        chooseFolder.setText("Choose a GDI or CUE folder"); view.addView(chooseFolder);
        chooseFolder.setOnClickListener(v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT_FOLDER));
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
        // A copy or build under way can be stopped: its compilers are ended, and what they compiled is kept for the next.
        stop = new Button(this); stop.setText("Stop"); stop.setAllCaps(false); view.addView(stop);
        stop.setOnClickListener(v -> {
            if (worker == null) return;
            worker.interrupt();
            stop.setEnabled(false);
            status.setText("Stopping…");
        });
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (logFiles().isEmpty()) { message("No log yet", "Build or start the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "msr-troubleshooting.log"), EXPORT_LOG);
        });
        backUp = new Button(this); backUp.setText("Back up saves"); backUp.setAllCaps(false); view.addView(backUp);
        backUp.setOnClickListener(v -> {
            if (!saveFolder(this).isDirectory()) { message("No saves yet", "Start the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, "msr-saves.zip"), BACK_UP);
        });
        restore = new Button(this); restore.setText("Restore saves"); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> new AlertDialog.Builder(this).setTitle("Restore saves")
            .setMessage("Replace this device's saves and settings with those in a zip made by \"Back up saves\"?")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Choose zip", (dialog, which) -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .setType("*/*").addCategory(Intent.CATEGORY_OPENABLE), RESTORE)).show());
        // The disc's copy and the build take gigabytes: they can be taken off the device, the saves kept.
        remove = new Button(this); remove.setText("Remove the game from this device…"); remove.setAllCaps(false); view.addView(remove);
        remove.setOnClickListener(v -> removeGame());
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        // Android 15 draws an app that targets it (targetSdk 35) edge to edge: without the system
        // bars' and the camera cutout's insets the title sat under the status bar and the last
        // buttons under the navigation bar.
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(
                android.view.WindowInsets.Type.systemBars() | android.view.WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return android.view.WindowInsets.CONSUMED;
        });
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && worker == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    // What a backup holds (SaveArchive leaves some of it out), and the saves a restore replaced, for its Undo.
    private static File saveFolder(Context c) { return new File(c.getFilesDir(), "qilin"); }
    private static File replacedSaves(Context c) { return new File(c.getFilesDir(), "saves-before-restore.zip"); }
    private void restored() {
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle("Saves restored").setMessage("The game uses them the next time it starts.")
            .setPositiveButton("OK", null).setNegativeButton("Undo", (dialog, which) -> {
                try (InputStream in = new FileInputStream(replacedSaves(this))) {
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
        if (!marker.isFile() || !marker.delete() || worker != null || !hasVulkan13()
            || !discFile(this).isFile() || !DeviceBuild.ready(this)) return false;
        startGame();
        return true;
    }
    // Play is off from here: a second tap before the game's screen came up started a second game activity,
    // which SDL refuses by ending the process, the first game with it.
    private void startGame() { startGame(80); }
    private Runnable waiting;  // for the last game's end

    // The game just left takes some seconds to end (its save is written last), and one started in its process
    // meanwhile ended with it: that end is waited for, eight seconds at most.
    private void startGame(int looks) {
        waiting = null;
        if (worker != null) return;
        play.setEnabled(false);
        if (looks > 0 && gameRunning()) {
            status.setText("The last game is still ending…");
            waiting = () -> startGame(looks - 1);
            play.postDelayed(waiting, 100);
            return;
        }
        startActivity(new Intent(this, GameActivity.class));
    }
    // The game's own process, there until it has ended.
    private boolean gameRunning() {
        java.util.List<android.app.ActivityManager.RunningAppProcessInfo> all =
            getSystemService(android.app.ActivityManager.class).getRunningAppProcesses();
        return all != null && all.stream().anyMatch(p -> p.processName.endsWith(":game"));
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
        resumed = true;
        WorkService.seen(this);
        MAIN.postDelayed(this::tellGameExit, 1000);  // (Android notes a process's end a moment after it)
        if (!restartGame()) update();
    }
    // A game that has just stopped by itself, said once.
    private void tellGameExit() {
        if (!resumed || worker != null) return;
        java.util.List<ApplicationExitInfo> runs = GameExit.last(this);
        if (runs.isEmpty()) return;
        ApplicationExitInfo run = runs.get(0);
        android.content.SharedPreferences seen = getSharedPreferences("launcher", MODE_PRIVATE);
        if (run.getTimestamp() <= seen.getLong("exit", 0)) return;
        seen.edit().putLong("exit", run.getTimestamp()).apply();
        String text = GameExit.text(run.getReason(), run.getStatus(), run.getImportance());
        if (!text.isEmpty() && System.currentTimeMillis() - run.getTimestamp() < 10 * 60 * 1000) message("The game stopped", text);
    }
    @Override protected void onPause() {
        play.removeCallbacks(waiting);
        resumed = false;
        super.onPause();
    }
    // The system's file picker; a device without one (some TV boxes, a stripped-down system) says so.
    private void pick(Intent intent, int request) {
        try {
            startActivityForResult(intent, request);
        } catch (android.content.ActivityNotFoundException e) {
            message("No file picker", "This device has no app for choosing files. Install a file manager, then try again.");
        }
    }
    private void selfTest() {
        Context app = getApplicationContext();
        work("self-test", "Self-test…", "Self-test", Report::describe, () -> {
            String result;
            try {
                DeviceBuild.selfTest(app, LauncherActivity::progress);
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            java.nio.file.Files.write(DeviceBuild.log(app).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            String shown = result.trim();
            MAIN.post(() -> doneStatus = shown);
        });
    }
    // The operation running (a copy, a build), which outlives this screen: a
    // screen made again while it runs (a display size, font or language change) shows its progress
    // and its end, where before the new screen sat idle with its buttons enabled and the result
    // went to the screen that had closed. All of these are used on the main thread only.
    private static final android.os.Handler MAIN = new android.os.Handler(android.os.Looper.getMainLooper());
    private static final java.util.Set<String> LONG_WORK = java.util.Set.of("disc-copy", "device-build");
    private static LauncherActivity current;
    private static Thread worker;
    private static String workerStatus = "", doneStatus, pendingTitle, pendingText;
    private static boolean askedNotifications;
    private boolean resumed;
    // There while a copy or a build is under way (Durable): one the app was ended in is told at the next start.
    private static File underway(Context c) { return new File(c.getFilesDir(), "work-underway"); }

    interface Work {
        void run() throws Exception;
    }
    interface Words {
        String of(Exception e);
    }

    private static void progress(String text) {
        MAIN.post(() -> {
            if (worker == null) return;
            workerStatus = text;
            WorkService.progress(text);
            if (current != null) current.status.setText(text);
        });
    }

    // Runs `task` on its own thread, `text` shown until it says more; a failure is shown under `failure` in `words`, a
    // stop as "Stopped.".
    private void work(String name, String text, String failure, Words words, Work task) {
        Context app = getApplicationContext();
        final boolean isLong = LONG_WORK.contains(name);
        Thread thread = new Thread(() -> {
            if (isLong) Durable.begin(underway(app), name);
            String title = null, message = null;
            boolean stopped = false;
            try {
                task.run();
            } catch (InterruptedException | java.io.InterruptedIOException e) {
                stopped = true;
            } catch (Exception e) {
                if (Thread.currentThread().isInterrupted()) stopped = true;
                else { title = failure; message = words.of(e); }
            }
            final String shownTitle = title, shownText = message;
            final boolean wasStopped = stopped;
            if (isLong) Durable.end(underway(app));
            MAIN.post(() -> {
                worker = null;
                WorkService.stop();
                if (wasStopped) doneStatus = "Stopped.";
                if (shownTitle != null) { pendingTitle = shownTitle; pendingText = shownText; }
                if (isLong && !wasStopped && (current == null || !current.resumed)) {
                    boolean build = name.equals("device-build");
                    WorkService.done(app, shownTitle != null ? shownTitle : build ? "Your game is built" : "Your game is copied",
                        shownTitle != null ? shownText : build ? "Ready to play." : doneStatus != null ? doneStatus : "Next: build it.");
                }
                if (current != null) current.update();
            });
        }, name);
        worker = thread;
        workerStatus = text;
        doneStatus = null;
        if (isLong) {
            // Android 13 shows the work's notification only once the player allows it: asked once a launch.
            if (!askedNotifications && checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                    != PackageManager.PERMISSION_GRANTED) {
                askedNotifications = true;
                requestPermissions(new String[] { android.Manifest.permission.POST_NOTIFICATIONS }, NOTIFICATIONS);
            }
            // The work goes on with the player in another app (or the screen off): WorkService keeps the
            // process from being ended as an idle background app's would be.
            WorkService.start(this, text);
        }
        update();
        thread.start();
    }

    @Override protected void onDestroy() {
        if (current == this) current = null;
        super.onDestroy();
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
    // The game was built here and its disc's copy is on the shared storage, which Android doesn't give now. The app
    // asked for the disc again, as if it had never been there.
    private boolean storageAway() {
        return getExternalFilesDir(null) == null && DeviceBuild.library(this).isFile();
    }
    static final String STORAGE_AWAY = "The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.";
    private void update() {
        boolean busy = worker != null;
        choose.setEnabled(!busy); chooseFolder.setEnabled(!busy); log.setEnabled(!busy);
        backUp.setEnabled(!busy); restore.setEnabled(!busy); remove.setEnabled(!busy);
        stop.setVisibility(busy ? android.view.View.VISIBLE : android.view.View.GONE);
        stop.setEnabled(busy && !worker.isInterrupted());
        // The screen stays on while a copy or a build runs (minutes): the screen going off sent the
        // app to the background, where Android may stop it part way.
        if (busy) getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (busy) { play.setEnabled(false); status.setText(workerStatus); return; }
        boolean supported = hasVulkan13();
        boolean imported = discFile(this).isFile();
        boolean ready = imported && DeviceBuild.ready(this), away = !imported && storageAway();
        if (away) { choose.setEnabled(false); chooseFolder.setEnabled(false); }
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : ready ? "Ready to play" : imported ? "Ready to build your game" : away ? STORAGE_AWAY : "Choose your game to get started");
        choose.setText(discFile(this).isFile() ? "Change game (CHD file)" : "Choose game (CHD file)");
        play.setText(DeviceBuild.installed(this) && !ready ? "Build game" : "Play");
        play.setEnabled(supported && imported);
        remove.setVisibility(imported ? android.view.View.VISIBLE : android.view.View.GONE);
        if (doneStatus != null) status.setText(doneStatus);
        if (pendingTitle != null) {
            String title = pendingTitle, text = pendingText;
            pendingTitle = pendingText = null;
            message(title, text);
        }
    }
    private void buildGame() {
        Context app = getApplicationContext();
        // The failed step's own error from the build log, not only "... failed (1). See the build log."
        work("device-build", "Preparing the build…", "Could not build the game",
            e -> Report.describe(e) + Report.lastLines(DeviceBuild.log(app), 8),
            () -> DeviceBuild.build(app, LauncherActivity::progress));
    }
    private void removeGame() {
        new AlertDialog.Builder(this).setTitle("Remove the game?")
            .setMessage("The disc copy and the build are taken off this device. Your saves are kept: add the disc again to play on where you were.")
            .setNegativeButton("Cancel", null).setPositiveButton("Remove", (dialog, which) -> {
                if (worker != null) return;
                Context app = getApplicationContext();
                work("game-removal", "Removing the game…", "Could not remove the game", Report::describe,
                    () -> DeviceBuild.removeGame(app, importDestination(app)));
            }).show();
    }
    private void message(String title, String text) {
        // A build or copy that ends after the player left the screen: no window to show it in
        // (showing it there crashed the app).
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    // The disc imported before, as an import (under its lock) sees it: kept until the new copy
    // is complete, unless it alone stands in the way of the new one (DiscSet.requireSpace).
    private static File previousDisc(Context c) {
        return DeviceBuild.importedImage(c, importDestination(c));
    }
    // The size of a chosen document, or -1 if its provider doesn't say.
    private static long documentSize(android.content.ContentResolver resolver, Uri uri) {
        try (android.database.Cursor c = resolver.query(uri,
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
        if (worker != null) return;
        Uri uri = data.getData();
        Context app = getApplicationContext();
        android.content.ContentResolver resolver = app.getContentResolver();
        java.util.List<File> logs = logFiles();
        work(request == IMPORT || request == IMPORT_FOLDER ? "disc-copy" : "saves",
            request == EXPORT_LOG ? "Exporting log…" : request == BACK_UP ? "Backing up saves…"
                : request == RESTORE ? "Restoring saves…" : "Copying disc image…",
            request == EXPORT_LOG ? "Could not save the log" : request == BACK_UP ? "Could not back up the saves"
                : request == RESTORE ? "Could not restore the saves" : "Could not use this disc",
            e -> Report.describe(e) + (request != IMPORT && request != IMPORT_FOLDER ? "" : "\n\n\"Save troubleshooting log\" saves the details."), () -> {
                if (request == IMPORT_FOLDER) {
                    DeviceBuild.importImage(app, importDestination(app), "disc.importing", temporary -> {
                        DiscSet.copyFolder(app, uri, temporary, previousDisc(app), copied -> {
                            long mb = copied / (1024 * 1024);
                            progress("Preparing your game… " + mb + " MB copied");
                        });
                        if (DeviceBuild.installed(app)) DeviceBuild.checkDisc(app, DiscSet.image(temporary));
                    });
                } else if (request == IMPORT) {
                    DeviceBuild.importImage(app, importDestination(app), "disc.importing", folder -> {
                        File temporary = new File(folder, "disc.chd");
                        try (InputStream in = resolver.openInputStream(uri)) {
                            if (in == null) throw new java.io.IOException("Cannot open the selected file.");
                            // Its first bytes before the rest: another kind of file is refused at
                            // once, not after copying all of it (a gigabyte of .bin, say), and
                            // before any room is made for it.
                            byte[] magic = in.readNBytes(8);
                            if (!DiscSet.isChd(magic))
                                throw new java.io.IOException("That file isn't a CHD disc image. For a GDI or CUE disc, "
                                    + "use \"Choose a GDI or CUE folder\" and pick the folder holding it and its track files.");
                            long expected = documentSize(resolver, uri);
                            DiscSet.requireSpace(folder, expected, previousDisc(app), at -> DeviceBuild.freeSpace(app, at));
                            if (expected > 0) DeviceBuild.makeRoom(app, folder.getAbsoluteFile().getParentFile(), expected);
                            if (!folder.mkdir()) throw new java.io.IOException("Cannot create the game folder.");
                            copyChd(in, magic, temporary);
                        }
                        if (DeviceBuild.installed(app)) DeviceBuild.checkDisc(app, temporary);
                    });
                } else if (request == BACK_UP) {
                    try (OutputStream out = resolver.openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the saves' file.");
                        SaveArchive.write(saveFolder(app), out);
                    }
                } else if (request == RESTORE) {
                    try (OutputStream out = new FileOutputStream(replacedSaves(app))) { SaveArchive.write(saveFolder(app), out); }
                    try (InputStream in = resolver.openInputStream(uri)) {
                        if (in == null) throw new java.io.IOException("Cannot read the saves' file.");
                        SaveArchive.restore(in, app.getFilesDir().toPath());
                    }
                } else if (request == EXPORT_LOG) {
                    try (OutputStream out = resolver.openOutputStream(uri)) {
                        if (out == null) throw new java.io.IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        for (File f : logs) {
                            out.write(("==== " + f.getName() + " ====\n").getBytes(java.nio.charset.StandardCharsets.UTF_8));
                            try (InputStream in = new FileInputStream(f)) {
                                while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                            }
                            out.write('\n');
                        }
                    }
                }
                if (request == RESTORE) MAIN.post(() -> { if (current != null) current.restored(); });
            });
    }
    // The rest of a chosen CHD file into target, after its first bytes (head), already read.
    private static void copyChd(InputStream in, byte[] head, File target) throws java.io.IOException {
        try (OutputStream out = new FileOutputStream(target)) {
            out.write(head);
            byte[] buffer = new byte[1024 * 1024]; int n; long copied = head.length, shown = -1;
            while ((n = in.read(buffer)) != -1) {
                if (Thread.interrupted()) throw new java.io.InterruptedIOException("Stopped.");
                out.write(buffer, 0, n); copied += n;
                long mb = copied / (1024 * 1024);
                if (mb / 8 != shown) {
                    shown = mb / 8;
                    progress("Preparing your game… " + mb + " MB copied");
                }
            }
        }
    }
}
