package io.github.qilin1066.wiisportswiiplay;

import org.libsdl.app.SDLActivity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.graphics.Insets;
import android.graphics.Color;
import android.graphics.Rect;
import android.content.res.ColorStateList;
import android.hardware.display.DisplayManager;
import android.view.InputDevice;
import android.view.Display;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.RelativeLayout;

// SDL's activity, with the touch controls over it and a Settings button for
// the game's settings menu (rp/src/android_touch.cpp has the natives).
public final class GameActivity extends SDLActivity {
    // The game to start (DeviceRecipe.games), from LauncherActivity.
    static final String GAME = "io.github.qilin1066.wiisportswiiplay.game";
    // Whether the touch controls are shown, from LauncherActivity's "Use touch controls" (its own setting,
    // which this process never reads: each process holds its own copy of a preferences file).
    static final String TOUCH = "io.github.qilin1066.wiisportswiiplay.touch";
    static final String TOUCH_SIZE = TOUCH + "Size", TOUCH_OPACITY = TOUCH + "Opacity";  // (percent, the launcher's too)
    static final String TOUCH_BUZZ = TOUCH + "Buzz";
    // The game process's own settings (the overlay's Tap): written by it alone.
    private static final String GAME_CONTROLS = "game-controls";
    // How long the game's own ending (rp/src/main.cpp's before_exit: the saves' last write) is waited for
    // when the screen closes, before the process ends. SDL's onDestroy waits 1 s only. LauncherActivity
    // waits longer for the process (DeviceBuild.endGameProcess).
    static final long EXIT_WAIT_MS = 5000;
    static native void nativeTouch(int buttons, int x, int y);
    static native void nativeConfigure(boolean touch, boolean tapA);
    static native void nativeResumed(boolean resumed);
    static native void nativeSurface();
    static native int nativeUiState();
    static native void nativeSaving(boolean saving);
    static native void nativeSettings();
    private TouchControls controls;
    private Button settings;
    private boolean touch;
    private final Handler handler = new Handler(Looper.getMainLooper());
    // The game's word (main.cpp): the pictures a second it shows, 0 for as many as the screen does. The screen's own rate
    // then follows where it can do so unseen: 60 pictures a second on a screen at 90 come unevenly, and one at 120 only
    // empties the battery.
    private static final int PICTURE_RATE=0x8001;
    private int pictureRate;
    private void askPictureRate() {
        Surface surface=mSurface.getHolder().getSurface();
        if (surface.isValid()) surface.setFrameRate(pictureRate,Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }
    @Override protected boolean onUnhandledMessage(int command,Object value) {
        if (command!=PICTURE_RATE || !(value instanceof Integer)) return false;
        pictureRate=(Integer)value;
        if (mSurface!=null) askPictureRate();
        return true;
    }
    // SDL reads the screen's rate only when the surface changes, and the game times its frames by it.
    private float screenRate;
    private final DisplayManager.DisplayListener screens=new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int display) {}
        @Override public void onDisplayRemoved(int display) {}
        @Override public void onDisplayChanged(int display) {
            Display screen=getDisplay();
            if (screen==null || screen.getDisplayId()!=display || mSurface==null) return;
            float rate=screen.getRefreshRate();
            Rect picture=mSurface.getHolder().getSurfaceFrame(), whole=getWindowManager().getMaximumWindowMetrics().getBounds();
            if (Math.abs(rate-screenRate)<0.5f || picture.isEmpty() || !mSurface.getHolder().getSurface().isValid()) return;
            screenRate=rate;
            nativeSetScreenResolution(picture.width(),picture.height(),whole.width(),whole.height(),
                getResources().getConfiguration().densityDpi/160f,rate);
            onNativeResize();
        }
    };
    private int looks;
    private final Runnable refresh = new Runnable() {
        @Override public void run() {
            if (controls == null || isFinishing()) return;
            // The battery saver, looked at every two seconds: the game draws only its own frames then (phone.hpp).
            if (looks++ % 60 == 0) nativeSaving(getSystemService(android.os.PowerManager.class).isPowerSaveMode());
            int state=nativeUiState();
            boolean open = (state & 1) != 0;
            // (4: the stick turns or angles the remote without a Nunchuk; 8: it steers, held sideways.)
            controls.setState(open,(state & 2) != 0,(state & 4) != 0,(state & 8) != 0);
            String caption=Say.it(GameActivity.this, open ? "Close" : "Settings");
            if (!caption.contentEquals(settings.getText())) settings.setText(caption);
            handler.postDelayed(this,33);
        }
    };
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (stale) {
            if (isTaskRoot()) startActivity(new android.content.Intent(this, LauncherActivity.class));
            finish();
            return;
        }
        if (mBrokenLibraries || mLayout == null) return;
        touch = getIntent().getBooleanExtra(TOUCH, true);
        // Tap is kept in a file of its own, which only the game writes: in "controls" too, the launcher
        // (another process, holding its own copy of that file) wrote its stale Tap back over the game's
        // when "Use touch controls" was changed. An earlier version's setting is read from there (never
        // written) until Tap is next changed.
        android.content.SharedPreferences own = getSharedPreferences(GAME_CONTROLS, MODE_PRIVATE);
        boolean tapA = own.contains("tapA") ? own.getBoolean("tapA", true)
            : getSharedPreferences("controls", MODE_PRIVATE).getBoolean("tapA", true);
        nativeConfigure(touch, tapA);
        controls = new TouchControls(this, touch, tapA,
            getIntent().getIntExtra(TOUCH_SIZE, 100), getIntent().getIntExtra(TOUCH_OPACITY, 100));
        controls.setPlaces(getIntent().getStringExtra(ArrangeActivity.PLACES));
        controls.setBuzz(getIntent().getBooleanExtra(TOUCH_BUZZ, false));
        if (mSurface!=null) mSurface.getHolder().addCallback(new SurfaceHolder.Callback() {
            // A new one after each time away; SDL's window is on it already (its callback was there first). SDL's own events
            // don't say it for sure: a pause and its end between two of the game's frames cancel each other out.
            @Override public void surfaceCreated(SurfaceHolder holder) {
                askPictureRate();
                try { nativeSurface(); } catch (UnsatisfiedLinkError old) { }  // (a game built by an older app: SDL's word alone, as before)
            }
            @Override public void surfaceChanged(SurfaceHolder holder,int format,int width,int height) {}
            @Override public void surfaceDestroyed(SurfaceHolder holder) {}
        });
        mLayout.addView(controls, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        float density=getResources().getDisplayMetrics().density;
        settings=new Button(this); settings.setText(Say.it(this, "Settings")); settings.setAllCaps(false); settings.setTextSize(12);
        settings.setFocusable(false); settings.setTextColor(Color.WHITE);
        settings.setBackgroundTintList(ColorStateList.valueOf(Color.argb(185,24,28,35)));
        RelativeLayout.LayoutParams position=new RelativeLayout.LayoutParams(Math.round(96*density),Math.round(48*density));
        position.addRule(RelativeLayout.ALIGN_PARENT_TOP); position.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
        position.topMargin=Math.round(8*density); position.rightMargin=Math.round(12*density);
        mLayout.addView(settings,position);
        settings.setOnClickListener(view -> { controls.release(); nativeSettings(); });
        settings.setOnApplyWindowInsetsListener((view,insets) -> {
            Insets safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            RelativeLayout.LayoutParams p=(RelativeLayout.LayoutParams)view.getLayoutParams();
            p.topMargin=safe.top+Math.round(8*density); p.rightMargin=safe.right+Math.round(12*density);
            view.setLayoutParams(p); return insets;
        });
    }
    // Back (the navigation bar's, the edge swipe, a keyboard's) opens the settings menu, and closes it, as
    // Settings and the desktop's Esc do; the menu's "Quit the game" asks before ending it. SDL's surface
    // took it as a key the game doesn't use, so Back did nothing at all. A controller's own Back (its
    // Select) is still the controller's, and a mouse's back button SDL's.
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (event.getAction() == KeyEvent.ACTION_DOWN) playedHere();
        if (controls != null && event.getAction() == KeyEvent.ACTION_DOWN && fromController(event.getSource())) controls.controllerUsed();
        if (controls != null && event.getKeyCode() == KeyEvent.KEYCODE_BACK
                && !org.libsdl.app.SDLControllerManager.isDeviceSDLJoystick(event.getDeviceId())
                && (event.getSource() & InputDevice.SOURCE_MOUSE) != InputDevice.SOURCE_MOUSE) {
            if (event.getAction() == KeyEvent.ACTION_UP && !event.isCanceled()) { controls.release(); nativeSettings(); }
            return true;
        }
        return super.dispatchKeyEvent(event);
    }
    // A controller's left stick or cross pad pushed well over (a resting stick's drift, a few hundredths,
    // isn't play): the touch controls step aside until the next touch (TouchControls.controllerUsed).
    // (Not its triggers or right stick: on some controllers those rest at an end, not in the middle.)
    private static final int[] CONTROLLER_AXES = { MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y };
    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (controls != null && event.getActionMasked() == MotionEvent.ACTION_MOVE && fromController(event.getSource()))
            for (int axis : CONTROLLER_AXES)
                if (Math.abs(event.getAxisValue(axis)) > 0.5f) { playedHere(); controls.controllerUsed(); break; }
        return super.dispatchGenericMotionEvent(event);
    }
    // A gamepad or a joystick (not a keyboard: a phone's own volume keys are one).
    private static boolean fromController(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
            || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }
    // The overlay's Tap: whether a touch on the picture presses A, kept for the next start.
    void tapChanged(boolean tapA) {
        getSharedPreferences(GAME_CONTROLS, MODE_PRIVATE).edit().putBoolean("tapA", tapA).apply();
        nativeConfigure(touch, tapA);
    }
    // Another window can keep Android's focus while the player plays (a handheld's floating panel, a game
    // sidebar, a chat bubble, the other half of a split screen): the game stood paused for as long, and touching it
    // didn't help. A touch or a press reaches this window only when it is meant for it, so one that arrives
    // tells the game that it is in front.
    private boolean resumed, toldInFront = true;
    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        toldInFront = hasFocus;
    }
    private void playedHere() {
        if (toldInFront || !resumed || controls == null) return;
        toldInFront = true;
        nativeFocusChanged(true);
    }
    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) playedHere();
        return super.dispatchTouchEvent(event);
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        if (controls != null) {
            nativeResumed(true);
            handler.post(refresh);
            getSystemService(DisplayManager.class).registerDisplayListener(screens, handler);
        }
    }
    @Override protected void onPause() {
        resumed = false;
        handler.removeCallbacks(refresh);
        getSystemService(DisplayManager.class).unregisterDisplayListener(screens);
        if (controls != null) { controls.release(); nativeResumed(false); }
        super.onPause();
    }
    // The game's screen closing ends its process (":game", app/build.gradle, for every kind of APK): the
    // next Play starts the game afresh in a new one, as SDL can't start twice in one process (its onCreate
    // would System.exit instead). The game is told to end and given EXIT_WAIT_MS to do so (its main
    // returned, its last saves written) before SDL's onDestroy, which waits 1 s only and then frees what
    // a still-running SDL thread would use; then the process ends.
    @Override protected void onDestroy() {
        boolean ending = isFinishing();
        Thread main = mSDLThread;
        if (ending && !mBrokenLibraries && main != null && main.isAlive()) {
            nativeSendQuit();
            try {
                main.join(EXIT_WAIT_MS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (!main.isAlive()) mSDLThread = null;  // (SDL's onDestroy then doesn't tell it again)
        }
        super.onDestroy();
        if (ending) android.os.Process.killProcess(android.os.Process.myPid());
    }
    private String game() {
        String game = getIntent().getStringExtra(GAME);
        return game != null ? game : DeviceRecipe.games(this).get(0);
    }
    @Override protected String[] getLibraries() { return new String[] { "main" }; }
    // Opened again from the recent apps after the game was removed, or after an update that needs a new build: there is
    // nothing to start, and the app's own screen says what to do.
    private boolean stale;

    @Override public void loadLibraries() {
        if (!DeviceBuild.installed(this)) { super.loadLibraries(); return; }
        stale = !DeviceBuild.ready(this, game());
        if (stale) throw new UnsatisfiedLinkError("The game has to be built first.");  // (SDL starts nothing then)
        // Always a new process (LauncherActivity starts a game only once the last game's process has
        // ended, DeviceBuild.endGameProcess): never a second game's library beside another's.
        System.load(getMainSharedObject());
    }
    @Override protected String getMainSharedObject() {
        return DeviceBuild.installed(this) ? DeviceBuild.library(this, game()).getAbsolutePath() : super.getMainSharedObject();
    }
    @Override protected String[] getArguments() {
        return new String[] { LauncherActivity.gameFolder(this, game()).getAbsolutePath() };
    }
}
