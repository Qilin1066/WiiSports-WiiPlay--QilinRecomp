package io.github.qilin1066.wiisportswiiplay;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.drawable.Icon;
import android.net.Uri;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.DocumentsContract;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

// The app's long work, a disc's copy (minutes) and a game's build on this device (half an hour or more),
// in a foreground service of its own: it carries on while the player uses another app or the screen is
// off, and while the app's screen is closed or made again. It ran on a thread of the screen's, which
// Android ended with the app once it was in the background a while, and a screen made again (a
// "Don't keep activities" phone, a low-memory one) neither showed it nor stopped a second one. Its
// notification shows how far it is and has Cancel; a wake lock keeps the processor going with the
// screen off; the outcome is shown on the app's screen when it is next in front (a notification when it
// isn't). One job at a time, as the build lock allows.
public final class BuildService extends Service {
    static final String BUILD = "io.github.qilin1066.wiisportswiiplay.build";
    static final String IMPORT = "io.github.qilin1066.wiisportswiiplay.import";
    static final String CANCEL = "io.github.qilin1066.wiisportswiiplay.cancel";
    static final String GAME = "io.github.qilin1066.wiisportswiiplay.game";
    private static final String CHANNEL = "builds";
    private static final int ONGOING = 1, FINISHED = 2;
    // Past Android's own six hours a day for this kind of service: a build never takes this long.
    private static final long WAKE_LOCK_MS = 6L * 60 * 60 * 1000;

    // A job's outcome, kept until the app's screen has shown it.
    static final class Result {
        final String title, text;
        final boolean failed;
        Result(String title, String text, boolean failed) { this.title = title; this.text = text; this.failed = failed; }
    }

    interface Listener { void changed(); }

    // The job's state, for the app's screen (the same process): read and written on the main thread only.
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static boolean running;
    private static String line = "";
    private static Result result;
    private static Listener listener;

    static boolean running() { return running; }
    static String line() { return line; }

    // The last job's outcome, once (null when there is none); its notification goes with it.
    static Result takeResult(Context context) {
        Result taken = result;
        result = null;
        if (taken != null) {
            NotificationManager manager = context.getSystemService(NotificationManager.class);
            if (manager != null) manager.cancel(FINISHED);
        }
        return taken;
    }

    // The app's screen, while it is shown (null when it isn't): told of every change.
    static void listen(Listener screen) { listener = screen; }

    private static void changed() {
        if (listener != null) listener.changed();
    }

    // A build of `game`, or a copy of the disc folder `tree` (game null), started from the app's screen.
    // False if Android refused to start it (the message is the outcome).
    static boolean start(Context context, String game, Uri tree) {
        if (running) return false;
        Intent intent = new Intent(context, BuildService.class).setAction(tree != null ? IMPORT : BUILD);
        if (game != null) intent.putExtra(GAME, game);
        if (tree != null) intent.setData(tree).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        running = true;
        line = tree != null ? "Copying the game…" : "Starting the build…";
        try {
            context.startForegroundService(intent);
        } catch (RuntimeException e) {  // (an app in the background may not start one)
            running = false;
            result = new Result(tree != null ? "Could not use this folder" : "Could not build the game",
                "Android didn't let the app start its work: " + LauncherActivity.reason(e) + " Try again with the app open.", true);
        }
        changed();
        return running;
    }

    static void cancel(Context context) {
        if (!running) return;
        line = "Cancelling…";
        changed();
        try {
            context.startService(new Intent(context, BuildService.class).setAction(CANCEL));
        } catch (RuntimeException e) {
            Log.w("QilinBuild", "Cannot send Cancel", e);
        }
    }

    private Thread worker;
    private volatile boolean cancelled;
    private PowerManager.WakeLock wakeLock;
    private String title = "";
    private long notified;

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent != null ? intent.getAction() : null;
        if (CANCEL.equals(action)) {
            if (worker != null) {
                cancelled = true;
                worker.interrupt();
                progress("Cancelling…", 0, 0);
            } else if (!running) stopSelf(startId);
            return START_NOT_STICKY;
        }
        if (!BUILD.equals(action) && !IMPORT.equals(action)) {
            if (worker == null) stopSelf(startId);
            return START_NOT_STICKY;
        }
        String game = intent.getStringExtra(GAME);
        Uri tree = intent.getData();
        title = BUILD.equals(action) && game != null ? "Building " + DeviceRecipe.title(this, game) : "Copying your game";
        // In the foreground at once: Android ends an app whose service doesn't say so within seconds.
        try {
            channel();
            startForeground(ONGOING, notification(line, 0, 0), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        } catch (RuntimeException e) {
            Log.w("QilinBuild", "Cannot run in the foreground", e);
            if (worker == null) {
                finish(new Result(IMPORT.equals(action) ? "Could not use this folder" : "Could not build the game",
                    "Android didn't let the app keep working in the background: " + LauncherActivity.reason(e), true));
            }
            return START_NOT_STICKY;
        }
        if (worker != null) return START_NOT_STICKY;  // (one at a time: the screen offers no second)
        running = true;
        cancelled = false;
        PowerManager power = getSystemService(PowerManager.class);
        if (power != null) {
            wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "qilin:build");
            wakeLock.setReferenceCounted(false);
            wakeLock.acquire(WAKE_LOCK_MS);
        }
        Context context = getApplicationContext();
        DeviceBuild.Progress progress = (text, done, total) -> MAIN.post(() -> progress(text, done, total));
        worker = new Thread(() -> {
            Result outcome;
            try {
                if (BUILD.equals(action)) {
                    if (game == null) throw new IOException("No game was chosen.");
                    DeviceBuild.build(context, game, progress);
                    String name = DeviceRecipe.title(context, game);
                    outcome = new Result(name + " is built", name + " is built. Tap Play " + name + ".", false);
                } else {
                    if (tree == null) throw new IOException("No folder was chosen.");
                    String added = importFolder(context, tree, progress);
                    String name = DeviceRecipe.title(context, added);
                    String next = DeviceBuild.installed(context) ? " Tap Build " + name + " to build it." : "";
                    outcome = new Result(name + " is added", name + " is added." + next, false);
                }
            } catch (Exception e) {
                // Cancel interrupts the job wherever it is: an InterruptedException, or the I/O error an
                // interrupted channel or copy throws.
                if (cancelled || e instanceof InterruptedException || e instanceof java.io.InterruptedIOException) {
                    outcome = new Result("Cancelled", BUILD.equals(action)
                        ? "The build was cancelled. Tap Build again to carry on where it stopped."
                        : "The copy was cancelled. Choose the folder again to copy it.", false);
                } else {
                    Log.w("QilinBuild", "The job failed", e);
                    outcome = new Result(BUILD.equals(action) ? "Could not build the game" : "Could not use this folder",
                        LauncherActivity.reason(e), true);
                }
            }
            Result finished = outcome;
            MAIN.post(() -> finish(finished));
        }, BUILD.equals(action) ? "device-build" : "disc-copy");
        worker.start();
        return START_NOT_STICKY;
    }

    // Android's limit on this kind of service (six hours a day, Android 15): stopped as Cancel stops it.
    @Override public void onTimeout(int startId, int type) {
        if (worker != null) {
            cancelled = true;
            worker.interrupt();
        }
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    @Override public void onDestroy() {
        if (worker != null) {
            cancelled = true;
            worker.interrupt();
        }
        releaseWakeLock();
        super.onDestroy();
    }

    private void releaseWakeLock() {
        if (wakeLock != null && wakeLock.isHeld()) wakeLock.release();
        wakeLock = null;
    }

    private void progress(String text, long done, long total) {
        if (!running) return;
        if (cancelled && !"Cancelling…".equals(text)) return;
        line = text;
        changed();
        // The notification at most once a second (Android drops quicker updates anyway).
        long now = SystemClock.uptimeMillis();
        if (now - notified < 1000 && !"Cancelling…".equals(text)) return;
        notified = now;
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager != null) manager.notify(ONGOING, notification(text, done, total));
    }

    private void finish(Result outcome) {
        worker = null;
        running = false;
        result = outcome;
        releaseWakeLock();
        stopForeground(STOP_FOREGROUND_REMOVE);
        // Said in a notification when the app's screen isn't there to say it.
        if (listener == null) {
            NotificationManager manager = getSystemService(NotificationManager.class);
            if (manager != null) {
                manager.notify(FINISHED, new Notification.Builder(this, CHANNEL)
                    .setSmallIcon(R.drawable.ic_notification).setContentTitle(outcome.title).setContentText(outcome.text)
                    .setStyle(new Notification.BigTextStyle().bigText(outcome.text))
                    .setContentIntent(openApp()).setAutoCancel(true).build());
            }
        }
        changed();
        stopSelf();
    }

    private void channel() {
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager == null) return;
        NotificationChannel builds = new NotificationChannel(CHANNEL, "Game builds and disc copies", NotificationManager.IMPORTANCE_LOW);
        builds.setDescription("How far a build or a disc copy is, and when it is done");
        manager.createNotificationChannel(builds);
    }

    private PendingIntent openApp() {
        Intent open = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (open == null) open = new Intent(this, LauncherActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        return PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private Notification notification(String text, long done, long total) {
        PendingIntent cancel = PendingIntent.getService(this, 1, new Intent(this, BuildService.class).setAction(CANCEL),
            PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        Notification.Builder builder = new Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_notification).setContentTitle(title).setContentText(text)
            .setOngoing(true).setOnlyAlertOnce(true).setCategory(Notification.CATEGORY_PROGRESS)
            .setContentIntent(openApp()).setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
            .addAction(new Notification.Action.Builder(Icon.createWithResource(this, R.drawable.ic_notification), "Cancel", cancel).build());
        if (total > 0) builder.setProgress(1000, (int) Math.min(1000, Math.max(0, done * 1000 / total)), false);
        else builder.setProgress(0, 0, true);
        return builder.build();
    }

    // The player's extracted disc folder (tree) copied in: its sys folder first, and which game it is (the
    // app tells, as the README says), then its files (the gigabytes), into that game's place. Returns the game.
    private static String importFolder(Context context, Uri uri, DeviceBuild.Progress progress)
            throws IOException, InterruptedException {
        ContentResolver resolver = context.getContentResolver();
        return DeviceBuild.importDisc(context, LauncherActivity.incoming(context),
            game -> LauncherActivity.importDestination(context, game), "disc.importing", temporary -> {
                String top = DocumentsContract.getTreeDocumentId(uri);
                DocumentTree.Entry files = DocumentTree.folder(resolver, uri, top, "files");
                DocumentTree.Entry dataFolder = DocumentTree.folder(resolver, uri, top, "DATA");
                DocumentTree.Entry dataFiles = dataFolder == null ? null : DocumentTree.folder(resolver, uri, dataFolder.id, "files");
                Set<String> later = new HashSet<>();
                if (files != null) later.add(files.id);
                if (dataFiles != null) later.add(dataFiles.id);
                // Dolphin's Extract Entire Disc writes the disc's other partitions beside DATA (the system
                // update's IOS files, a channel): never the game's, and hundreds of MB copied unasked, before
                // the space check. Not copied.
                if (dataFolder != null)
                    for (String other : new String[] {"UPDATE", "CHANNEL", "INSTALL"}) {
                        DocumentTree.Entry partition = DocumentTree.folder(resolver, uri, top, other);
                        if (partition != null) later.add(partition.id);
                    }
                long copied = copy(resolver, uri, top, temporary, 0, later, 0, progress);
                File discFolder = new File(temporary, "sys").isDirectory() || dataFolder == null ? temporary : new File(temporary, "DATA");
                DocumentTree.Entry discFiles = discFolder == temporary ? files : dataFiles;
                if (discFiles != null && new File(discFolder, "sys").isDirectory()) {
                    File filesFolder = new File(discFolder, "files");
                    if (DeviceBuild.installed(context)) {
                        progress.say("Checking which game it is…");
                        if (!filesFolder.mkdir()) throw new IOException("Cannot prepare the game's copy.");
                        DeviceBuild.identifyEarly(context, discFolder);
                        if (!filesFolder.delete()) throw new IOException("Cannot prepare the game's copy.");
                    }
                    // Room for it, said before the copy rather than as "no space" gigabytes into it
                    // (with 1 GB to spare: the build needs its own room after, which it checks).
                    long needed = DocumentTree.size(resolver, uri, discFiles.id), free = temporary.getUsableSpace();
                    if (needed + (1L << 30) > free)
                        throw new IOException(String.format(Locale.ROOT,
                            "The disc's files need %.1f GB free on this device and %.1f GB are free. Free some space, then add the disc again.",
                            (needed + (1L << 30)) / 1e9, free / 1e9));
                    copied = copy(resolver, uri, discFiles.id, filesFolder, copied, Set.of(), copied + needed, progress);
                }
                // (Another layout's files folder, not the disc's: copied too, as before.)
                if (files != null && discFiles != files) copy(resolver, uri, files.id, new File(temporary, "files"), copied, Set.of(), 0, progress);
                File inside = new File(temporary, "DATA");
                if (!LauncherActivity.complete(temporary) && !LauncherActivity.complete(inside))
                    throw new IOException("This folder isn't a whole extracted disc: it needs sys/main.dol, sys/boot.bin, "
                        + "sys/fst.bin and files (or the DATA folder holding them). Extract the entire disc with Dolphin.");
                if (DeviceBuild.installed(context)) progress.say("Checking which game it is…");
                return LauncherActivity.complete(inside) ? inside : temporary;
            });
    }

    // One folder of the tree copied, its progress in MB (of `total` bytes, when known).
    private static long copy(ContentResolver resolver, Uri tree, String id, File into, long copied, Set<String> skip, long total,
                             DeviceBuild.Progress progress) throws IOException {
        return DocumentTree.copy(resolver, tree, id, into, copied, true, 64L << 20, bytes -> progress.step(total > 0
            ? String.format(Locale.ROOT, "Copying your game… %d of %d MB", bytes >> 20, total >> 20)
            : "Copying your game… " + (bytes >> 20) + " MB copied", bytes, total), skip);
    }
}
