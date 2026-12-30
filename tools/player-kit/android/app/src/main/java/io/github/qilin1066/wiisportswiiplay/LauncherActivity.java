package io.github.qilin1066.wiisportswiiplay;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;

// The app's first screen: the games' extracted discs copied in from the
// phone's storage (the folders the player extracted with Dolphin on their PC),
// each game's Build or Play, the touch controls' switch, help, and the last
// run's log. The on-device app is one for all the games: each disc copied in
// is told which game it is (DeviceRecipe.gameOf) and kept as that game's, with
// its own build and saves, beside the other games'.
public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, NOTIFY = 3, IMAGE = 4, EXPORT_SAVES = 5, IMPORT_SAVES = 6;
    private Button choose, image, log, saves, restore, remove, cancel;
    // Each game's Build or Play button (DeviceRecipe.games), shown once its disc is copied in.
    private final List<Button> games = new ArrayList<>();
    // The screen's own short work under way (the start-up's, a game starting, the log's export); a build
    // or a disc copy is BuildService's, which outlives this screen.
    private boolean copying;
    private boolean askedNotifications;
    // The start-up's own work under way (the earlier install's copy taken over), and a disc or log
    // chosen meanwhile: the picker's answer can reach a recreated activity before that work is done
    // (its process ended while the picker was open), and it was dropped without a word.
    private boolean starting;
    private boolean leaving;  // a game was started and its screen isn't there yet: a second tap ended it again
    private int pendingRequest;
    private Intent pendingData;
    private TextView status;
    private static File discs(Context c) {
        File dir = c.getExternalFilesDir(null);
        return dir != null ? dir : c.getFilesDir();
    }
    // A game's copied disc: <the app's external files>/<game>/disc, holding sys and files
    // (or the DATA folder Dolphin's "Extract Entire Disc" makes, inside it).
    private static File discRoot(Context c, String game) {
        return DeviceBuild.importedImage(c, game, importDestination(c, game));
    }
    static File importDestination(Context c, String game) { return new File(discs(c), game + "/disc"); }
    // A chosen disc's copy, until it is told which game it is (DeviceBuild.importDisc).
    static File incoming(Context c) { return new File(discs(c), "disc.incoming"); }
    // A chosen disc image's copy, while it is unpacked into incoming (BuildService.importImage), and the
    // folder the unpacking writes before it is renamed to incoming (qilin extract's): both cleared at the
    // app's start if the app was closed in the middle (DeviceBuild.clearInterruptedImports).
    static File incomingImage(Context c) { return new File(discs(c), "disc-image.rvz"); }
    private static File incomingPartial(Context c) { return new File(discs(c), ".disc.incoming.partial"); }
    // Touch controls are on by default where there is a touchscreen: on a TV box or a console-like
    // device without one (a controller's only), the overlay covered the picture until it was switched off.
    // A slider for a percentage of the touch controls' looks (100: as they come), with its value in words.
    private void percent(LinearLayout view, android.content.SharedPreferences preferences, String key, String name, int least, int most) {
        TextView words = new TextView(this); view.addView(words);
        android.widget.SeekBar bar = new android.widget.SeekBar(this); bar.setContentDescription(Say.it(this, name)); view.addView(bar);
        int now = Math.max(least, Math.min(most, preferences.getInt(key, 100)));
        words.setText(Say.it(this, name + ": " + now + "%"));
        bar.setMax((most - least) / 5); bar.setProgress((now - least) / 5);
        bar.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(android.widget.SeekBar b, int step, boolean byPlayer) {
                words.setText(Say.it(LauncherActivity.this, name + ": " + (least + step * 5) + "%"));
                if (byPlayer) preferences.edit().putInt(key, least + step * 5).apply();
            }
            @Override public void onStartTrackingTouch(android.widget.SeekBar b) {}
            @Override public void onStopTrackingTouch(android.widget.SeekBar b) {}
        });
    }
    private boolean touchDefault() { return getPackageManager().hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN); }
    static File gameFolder(Context c, String game) {
        File data = new File(discRoot(c, game), "DATA");
        return complete(data) ? data : discRoot(c, game);
    }
    static boolean complete(File folder) {
        return new File(folder, "sys/main.dol").isFile() && new File(folder, "sys/boot.bin").isFile()
            && new File(folder, "sys/fst.bin").isFile() && new File(folder, "files").isDirectory();
    }
    // The Vulkan version the device declares, 0 for none (VulkanSupport).
    private int vulkanVersion() {
        int version = 0;
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name)) version = Math.max(version, f.version);
        return version;
    }
    private String title() { return getString(R.string.app_name); }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView name = new TextView(this);
        name.setText(Say.it(this, title())); name.setTextSize(28);
        name.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(name);
        TextView notice = new TextView(this);
        notice.setText(Say.it(this, "Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3"));
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(Say.it(this, DeviceBuild.installed(this)
            ? "Choose your own extracted disc folder, or your .rvz or .wia disc image: " + DeviceRecipe.names() + ". The app tells which game it is "
              + "and copies it in; then build that game on this device. With several discs, add each: every game keeps "
              + "its own copy, build and saves."
            : "Choose the folder of your extracted disc: the same one you built this app from on your PC, "
              + "the folder holding sys and files. It is copied onto this phone, so allow space for a full copy."));
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT));
        // A disc image, unpacked on the phone by the app's own reader (qilin extract, as the desktop setup
        // reads them): RVZ and WIA, which keep the game's partition decrypted. The app with the compiler
        // only (a personal APK has no qilin): it took an extracted folder alone, made on a computer.
        image = new Button(this); image.setAllCaps(false); image.setText(Say.it(this, "Choose a disc image (.rvz, .wia)"));
        if (DeviceBuild.installed(this)) view.addView(image);
        image.setOnClickListener(v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("*/*"), IMAGE));
        for (String game : DeviceRecipe.games(this)) {
            Button play = new Button(this); play.setAllCaps(false); view.addView(play); games.add(play);
            play.setOnClickListener(v -> {
                if (DeviceBuild.ready(this, game)) startGame(game);
                else buildGame(game);
            });
        }
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        CheckBox touch = new CheckBox(this); touch.setText(Say.it(this, "Use touch controls"));
        touch.setChecked(preferences.getBoolean("touch", touchDefault())); view.addView(touch);
        touch.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch", checked).apply());
        percent(view, preferences, "touchSize", "Size of the touch controls", 50, 150);
        percent(view, preferences, "touchOpacity", "Strength of the touch controls", 20, 100);
        CheckBox buzz = new CheckBox(this); buzz.setText(Say.it(this, "Feel each press"));
        buzz.setChecked(preferences.getBoolean("touch-buzz", false)); view.addView(buzz);
        buzz.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch-buzz", checked).apply());
        Button arrange = new Button(this);
        arrange.setText(R.string.arrange_touch_controls);
        arrange.setAllCaps(false);
        arrange.setOnClickListener(v -> startActivity(new Intent(this, ArrangeActivity.class)));
        view.addView(arrange);
        Button help = new Button(this); help.setText(Say.it(this, "Controls & setup help")); help.setAllCaps(false); view.addView(help);
        help.setOnClickListener(v -> message("Playing " + title(),
            "Game folder: extract your own disc (USA, revision 1) with Dolphin on your PC (right-click the game, Properties, "
            + "Filesystem, right-click the disc, Extract Entire Disc), copy that folder to this phone and choose it here. "
            + (DeviceBuild.installed(this) ? "A .rvz or .wia image of the disc can be chosen as it is (Choose a disc image): "
              + "the app unpacks it. An .iso or .wbfs image can't be read on the phone: convert it to RVZ with Dolphin "
              + "(right-click the game, Convert File) or extract it.\n\n" : "\n\n")
            + "Touch controls: a touch on the picture points the Wii Remote there and presses A (Tap: aim points only, for "
            + "aiming while you press B or another button). A, B, 1, 2, −, Home and + are the remote's buttons. The stick is "
            + "the Nunchuk's when the game has one plugged in (with C, Z and its thrust); without one, where the game is played "
            + "by turning the remote itself it is labelled Steer or Angle and does that, and elsewhere it is the remote's "
            + "cross pad. Playing with a controller hides the touch controls; touch the screen to bring them back.\n\n"
            + "Motion: drag on Swing the way to swing and let go to strike, as the desktop's swing keys do. Hold Tilt to "
            + "twist (left, right) or tilt (up, down). Thrust, Flick, Shake, Sideways (held like a NES pad, for Charge!) and "
            + "Recentre are the desktop's motion keys.\n\n"
            + "Tap Settings in-game for the touch-operated settings menu. Switch off touch controls to play with a controller; "
            + "Settings stays available either way.\n\n"
            + "The game's reset, and restoring a save, close the game and bring you back here: tap Play again to restart."));
        log = new Button(this); log.setText(Say.it(this, "Save troubleshooting log")); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Build or start the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logFile().getName()), EXPORT_LOG);
        });
        // The saves (every game's flash, Miis, save history and settings) in one zip the player keeps where
        // they like: the app's own folder is private (no backup, no file manager) and goes with the app
        // when it is uninstalled. And back, over the saves here. (From Punch-Out!! QilinRecomp.)
        saves = new Button(this); saves.setText(Say.it(this, "Export saves")); saves.setAllCaps(false); view.addView(saves);
        saves.setOnClickListener(v -> {
            if (!dataFolder().isDirectory()) { message("No saves yet", "Play a game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, title() + "-saves.zip"), EXPORT_SAVES);
        });
        restore = new Button(this); restore.setText(Say.it(this, "Import saves")); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> new AlertDialog.Builder(this).setTitle(Say.it(this, "Import saves"))
            .setMessage(Say.it(this, "Replace this phone's saves with those in a saves zip exported by this app? Saves the zip doesn't hold are kept. If the import fails, the saves here stay as they were."))
            .setNegativeButton(Say.it(this, "Cancel"), null)
            .setPositiveButton(Say.it(this, "Choose zip"), (dialog, which) -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .setType("*/*").addCategory(Intent.CATEGORY_OPENABLE), IMPORT_SAVES))
            .show());
        remove = new Button(this); remove.setText(Say.it(this, "Remove a game from this device…")); remove.setAllCaps(false); view.addView(remove);
        remove.setOnClickListener(v -> chooseGameToRemove());
        // A build or a copy under way (BuildService) can be stopped; a build carries on where it stopped.
        cancel = new Button(this); cancel.setText(Say.it(this, "Cancel")); cancel.setAllCaps(false); view.addView(cancel, 3);
        cancel.setOnClickListener(v -> BuildService.cancel(this));
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        // Android 15 draws apps under the status bar, the navigation bar and a camera's cut-out.
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(
                android.view.WindowInsets.Type.systemBars() | android.view.WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return android.view.WindowInsets.CONSUMED;
        });
        if (android.os.Build.VERSION.SDK_INT >= 35) {  // the bars' own icons, white on this light screen
            int dark = android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
            getWindow().getInsetsController().setSystemBarsAppearance(dark, dark);
        }
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        boolean selfTest = BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false);
        // An earlier version of this app held one disc copy: it becomes its game's. Off the UI thread: an
        // interrupted earlier build's files (hundreds of MB) are deleted with it, and Android ends an app
        // whose screen doesn't answer for five seconds.
        copying = true;
        starting = true;
        update();
        status.setText(Say.it(this, "Getting ready…"));
        boolean fresh = state == null;
        new Thread(() -> {
            try {
                DeviceBuild.adoptSingleGameInstall(this, new File(discs(this), "disc"), game -> importDestination(this, game));
            } catch (RuntimeException e) {
                android.util.Log.w("QilinImport", "Cannot take over the earlier app's game copy", e);
            }
            if (fresh) DeviceBuild.clearInterruptedImports(this, incoming(this), "disc.importing", game -> importDestination(this, game),
                new File(discs(this), "disc"), incomingImage(this), incomingPartial(this));
            runOnUiThread(() -> {
                copying = false;
                starting = false;
                if (gone()) return;
                BuildService.noteStoppedJob(this);
                refresh();
                if (pendingData != null) {
                    Intent chosen = pendingData;
                    pendingData = null;
                    handleResult(pendingRequest, chosen);
                } else if (selfTest) selfTest();
            });
        }, "earlier-install").start();
    }
    // What went wrong, in words: an exception's own message (some have none, and an empty box said
    // nothing), a full phone said as such rather than as "ENOSPC".
    static String reason(Throwable e) {
        if (LostSource.is(e)) return LostSource.TEXT;
        String text = e.getMessage();
        if (text == null || text.isEmpty()) text = e.toString();
        if (text.contains("ENOSPC") || text.contains("No space left"))
            return "This phone is out of free space. Free some (a whole extracted disc needs room for its copy, and a build "
                + "needs several GB more), then try again.";
        return text;
    }
    private void selfTest() {
        copying = true; update();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(this, (value, done, total) -> runOnUiThread(() -> { if (!gone()) status.setText(Say.it(this, value)); }));
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(this).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (IOException ignored) {}
            String shown = result.trim();
            runOnUiThread(() -> { if (gone()) return; copying = false; update(); status.setText(Say.it(this, shown)); });
        }, "self-test").start();
    }
    // The games' data folders (host/src/paths.cpp's user folder): qilin/<game>/.
    private File dataFolder() { return new File(getFilesDir(), "qilin"); }
    // The newest of the build log and the games' own logs: the one the last "See the build log", or
    // the game last played, meant.
    private File logFile() {
        File newest = DeviceBuild.log(this);
        for (String game : DeviceRecipe.games(this)) {
            File log = new File(getFilesDir(), "qilin/" + game + "/" + game + ".log");
            if (log.isFile() && (!newest.isFile() || log.lastModified() > newest.lastModified())) newest = log;
        }
        return newest;
    }
    // This screen closed (or made again: its replacement shows the work's outcome): what a thread of its
    // own finds is left unsaid. A dialog on a closed screen ended the app.
    private boolean gone() { return isFinishing() || isDestroyed(); }
    private boolean busy() { return copying || BuildService.running(); }
    @Override protected void onStart() {
        super.onStart();
        leaving = false;
        BuildService.listen(this::refresh);
        refresh();
    }
    @Override protected void onResume() {
        super.onResume();
        if (leaving) { leaving = false; refresh(); }
        // (Android notes a process's end a moment after it.)
        choose.postDelayed(this::tellGameExit, 1000);
    }
    // A game that has just stopped by itself, said once: it left the player on "Ready to play" without a word.
    private void tellGameExit() {
        if (gone()) return;
        List<android.app.ApplicationExitInfo> runs = GameExit.last(this);
        if (runs.isEmpty()) return;
        android.app.ApplicationExitInfo run = runs.get(0);
        android.content.SharedPreferences seen = getSharedPreferences("launcher", MODE_PRIVATE);
        if (run.getTimestamp() <= seen.getLong("exit", 0)) return;
        seen.edit().putLong("exit", run.getTimestamp()).apply();
        String text = GameExit.text(run.getReason(), run.getStatus(), run.getImportance());
        if (!text.isEmpty() && System.currentTimeMillis() - run.getTimestamp() < 10 * 60 * 1000) message("The game stopped", text);
    }
    @Override protected void onStop() {
        BuildService.listen(null);
        super.onStop();
    }
    // BuildService's job: its line while it runs, and its outcome once, when this screen is in front.
    private void refresh() {
        if (gone()) return;
        update();
        if (BuildService.running()) status.setText(Say.it(this, BuildService.line()));
        if (copying) return;
        BuildService.Result result = BuildService.takeResult(this);
        if (result == null) return;
        if (result.failed) message(result.title, result.text);
        else status.setText(Say.it(this, result.text));
    }
    // The game was built here and its disc's copy is on the shared storage, which Android doesn't give now. The app
    // asked for the disc again, as if it had never been there.
    private boolean storageAway() {
        return getExternalFilesDir(null) == null && DeviceRecipe.games(this).stream().anyMatch(game -> DeviceBuild.library(this, game).isFile());
    }
    static final String STORAGE_AWAY = "The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.";
    private void update() {
        boolean busy = busy();
        choose.setEnabled(!busy); image.setEnabled(!busy); log.setEnabled(!copying);
        saves.setEnabled(!copying); restore.setEnabled(!busy); remove.setEnabled(!busy);
        cancel.setVisibility(BuildService.running() ? android.view.View.VISIBLE : android.view.View.GONE);
        if (busy) { for (Button play : games) play.setEnabled(false); return; }
        int vulkan = vulkanVersion();
        boolean supported = VulkanSupport.enough(vulkan);
        int imported = 0, ready = 0;
        for (int i = 0; i < games.size(); ++i) {
            String game = DeviceRecipe.games(this).get(i);
            boolean has = complete(gameFolder(this, game));
            boolean built = has && DeviceBuild.ready(this, game);
            if (has) ++imported;
            if (built) ++ready;
            Button play = games.get(i);
            play.setVisibility(has ? android.view.View.VISIBLE : android.view.View.GONE);
            play.setText(Say.it(this, (DeviceBuild.installed(this) && !built ? "Build " : "Play ") + DeviceRecipe.title(this, game)));
            play.setEnabled(supported && has && !leaving);
        }
        remove.setVisibility(imported > 0 ? android.view.View.VISIBLE : android.view.View.GONE);
        boolean away = imported == 0 && storageAway();
        if (away) { choose.setEnabled(false); image.setEnabled(false); }
        status.setText(Say.it(this, !supported ? VulkanSupport.status(vulkan)
            : away ? STORAGE_AWAY : imported == 0 ? "Choose your game's folder to get started" : ready == imported ? "Ready to play" : "Ready to build your game"));
        choose.setText(Say.it(this, imported == 0 ? "Choose game folder" : DeviceBuild.installed(this) ? "Add or change a game folder" : "Change game folder"));
    }
    // The system's folder or file picker; a device without one (some TV boxes have no Files app) said
    // so instead of ending the app.
    private void pick(Intent intent, int request) {
        try {
            startActivityForResult(intent, request);
        } catch (ActivityNotFoundException e) {
            message("No file picker", "This device has no app to choose folders and files with (Android's Files app). "
                + "Install or enable one, then try again.");
        }
    }
    // Android 13's notification permission, asked once a launch when a build or a copy starts: its
    // progress and its end are shown there. Without it the work runs all the same.
    private void askNotifications() {
        if (askedNotifications || checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                == PackageManager.PERMISSION_GRANTED) return;
        askedNotifications = true;
        requestPermissions(new String[] { android.Manifest.permission.POST_NOTIFICATIONS }, NOTIFY);
    }
    private void buildGame(String game) {
        askNotifications();
        BuildService.start(this, game, null, false);
        refresh();
    }
    // The game in a new :game process: the last game's, should it still be ending, ends first
    // (DeviceBuild.endGameProcess), so that no process ever holds two games' libraries.
    private void chooseGameToRemove() {
        List<String> here = new java.util.ArrayList<>();
        for (String game : DeviceRecipe.games(this)) if (complete(gameFolder(this, game))) here.add(game);
        if (here.size() == 1) { askToRemove(here.get(0)); return; }
        String[] names = here.stream().map(game -> DeviceRecipe.title(this, game)).toArray(String[]::new);
        new AlertDialog.Builder(this).setTitle(Say.it(this, "Remove which game?")).setItems(names, (d, which) -> askToRemove(here.get(which)))
            .setNegativeButton(Say.it(this, "Cancel"), null).show();
    }
    private void askToRemove(String game) {
        new AlertDialog.Builder(this).setTitle(Say.it(this, "Remove " + DeviceRecipe.title(this, game) + "?"))
            .setMessage(Say.it(this, "The disc's copy and the build are taken off this device. A game still open is closed. The saves are kept: "
                + "choose the disc again to play on where you were."))
            .setPositiveButton(Say.it(this, "Remove"), (d, which) -> removeGame(game))
            .setNegativeButton(Say.it(this, "Cancel"), null).show();
    }
    private void removeGame(String game) {
        if (busy()) return;
        copying = true;
        update();
        status.setText(Say.it(this, "Removing " + DeviceRecipe.title(this, game) + "…"));
        new Thread(() -> {
            String failed = null;
            try {
                if (!DeviceBuild.endGameProcess(this)) throw new IOException("The game is still closing. Try again in a moment.");
                DeviceBuild.removeGame(this, game, importDestination(this, game));
            } catch (Exception e) {
                failed = reason(e);
            }
            String said = failed;
            runOnUiThread(() -> {
                copying = false;
                if (gone()) return;
                refresh();
                if (said != null) message("Could not remove the game", said);
            });
        }, "game-remove").start();
    }
    private void startGame(String game) {
        copying = true;
        update();
        status.setText(Say.it(this, "Starting " + DeviceRecipe.title(this, game) + "…"));
        new Thread(() -> {
            boolean ended;
            try {
                ended = DeviceBuild.endGameProcess(this);
            } catch (InterruptedException e) {
                ended = false;
            }
            boolean start = ended;
            runOnUiThread(() -> {
                copying = false;
                if (gone()) return;
                leaving = start;
                refresh();
                // The touch switch goes with the game: the game's process never reads this one's settings.
                if (start) startActivity(new Intent(this, GameActivity.class).putExtra(GameActivity.GAME, game)
                    .putExtra(GameActivity.TOUCH, getSharedPreferences("controls", MODE_PRIVATE).getBoolean("touch", touchDefault()))
                    .putExtra(ArrangeActivity.PLACES, getSharedPreferences("controls", MODE_PRIVATE).getString("touch-places", null))
                    .putExtra(GameActivity.TOUCH_BUZZ, getSharedPreferences("controls", MODE_PRIVATE).getBoolean("touch-buzz", false))
                    .putExtra(GameActivity.TOUCH_SIZE, getSharedPreferences("controls", MODE_PRIVATE).getInt("touchSize", 100))
                    .putExtra(GameActivity.TOUCH_OPACITY, getSharedPreferences("controls", MODE_PRIVATE).getInt("touchOpacity", 100)));
                else message("Could not start the game", "The last game is still closing. Try again in a moment.");
            });
        }, "game-start").start();
    }
    // A new document (the picker's CREATE_DOCUMENT), opened to write: "wt" first, and "w" where the
    // provider refuses that mode (some cloud and network providers take "w" alone), where the log
    // couldn't be saved at all. The document is new and empty, so "w" leaves nothing of an old one.
    private OutputStream openNew(Uri uri) throws IOException {
        try {
            OutputStream out = getContentResolver().openOutputStream(uri, "wt");
            if (out != null) return out;
        } catch (IOException | IllegalArgumentException | UnsupportedOperationException e) {
            android.util.Log.w("QilinLog", "The chosen place refuses mode wt: writing with w", e);
        }
        return getContentResolver().openOutputStream(uri, "w");
    }
    private void message(String title, String text) {
        if (gone()) return;
        new AlertDialog.Builder(this).setTitle(Say.it(this, title)).setMessage(Say.it(this, text)).setPositiveButton("OK", null).show();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == NOTIFY || result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying && starting) {  // (taken up when the start-up's work is done)
            pendingRequest = request;
            pendingData = data;
            return;
        }
        if (busy()) {  // (a folder chosen while a build runs: nothing was said)
            message(request == IMPORT ? "Could not use this folder" : request == IMAGE ? "Could not use this image"
                    : request == EXPORT_SAVES ? "Could not export the saves" : request == IMPORT_SAVES ? "Could not import the saves"
                    : "Could not save the log",
                "The app is busy with a build or a copy. When it is done, try again.");
            return;
        }
        handleResult(request, data);
    }
    private void handleResult(int request, Intent data) {
        Uri uri = data.getData();
        if (request == IMPORT || request == IMAGE) {
            // The copy is BuildService's: it carries on with the app in the background.
            askNotifications();
            BuildService.start(this, null, uri, request == IMAGE);
            refresh();
            return;
        }
        if (request == EXPORT_SAVES || request == IMPORT_SAVES) { moveSaves(request == IMPORT_SAVES, uri); return; }
        if (request != EXPORT_LOG) return;
        copying = true; update();
        status.setText(Say.it(this, "Exporting log…"));
        File source = logFile();
        new Thread(() -> {
            try {
                try (InputStream in = new FileInputStream(source);
                     OutputStream out = openNew(uri)) {
                    if (out == null) throw new IOException("Cannot write the log.");
                    byte[] buffer = new byte[65536]; int n;
                    while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                }
                runOnUiThread(() -> { copying = false; if (!gone()) { refresh(); status.setText(Say.it(this, "The log is saved.")); } });
            } catch (Exception e) {
                runOnUiThread(() -> { copying = false; if (!gone()) { refresh(); message("Could not save the log", reason(e)); } });
            }
        }, "log-export").start();
    }
    // The game's process ends first (its last saves written): an import under a running game would be
    // written over by it, an export could catch a save half written.
    private void moveSaves(boolean in, Uri uri) {
        copying = true; update();
        status.setText(Say.it(this, in ? "Importing saves…" : "Exporting saves…"));
        File folder = dataFolder();
        new Thread(() -> {
            String done;
            try {
                if (!DeviceBuild.endGameProcess(this)) throw new IOException("The last game is still closing. Try again in a moment.");
                if (in) {
                    try (InputStream zip = getContentResolver().openInputStream(uri)) {
                        if (zip == null) throw new IOException("Cannot read the saves' file.");
                        int restored = SaveArchive.restore(zip, folder.toPath().getParent());
                        done = restored + (restored == 1 ? " file" : " files") + " restored. The games use them the next time they start.";
                    }
                } else {
                    try (OutputStream zip = openNew(uri)) {
                        if (zip == null) throw new IOException("Cannot write the saves' file.");
                        SaveArchive.write(folder, zip);
                    }
                    done = "The saves are exported.";
                }
            } catch (Exception e) {
                runOnUiThread(() -> { copying = false; if (!gone()) { refresh();
                    message(in ? "Could not import the saves" : "Could not export the saves", reason(e)); } });
                return;
            }
            String said = done;
            runOnUiThread(() -> { copying = false; if (!gone()) { refresh(); status.setText(Say.it(this, said)); } });
        }, "saves").start();
    }
}
