package org.policenauts.pc98;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/** The screen: the game's picture, a message before it can start, and scanlines on top. */
public final class MainActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("policenauts");
    }

    private static native void nativeStart(String files, String game, String cue, boolean skipIntro);
    private static native void nativeSurface(Surface surface);
    private static native void nativeMove(int dx, int dy);
    private static native void nativeClick(int button);
    private static native void nativeTap(int x, int y);
    private static native void nativeVolume(int voice, int music);
    private static native void nativePause(boolean paused);
    private static native void nativeSmooth(boolean smooth);
    private static native void nativeFastForward(boolean on);

    /** How long a finger rests, without moving, before the game fast-forwards. */
    private static final int HOLD_MILLISECONDS = 500;

    private SurfaceView picture;
    private TextView message;
    private SettingsMenu settings;
    private float downX, downY, lastX, lastY, restX, restY;
    private long downTime;
    private boolean dragged;
    private int fingers;
    private TextView badge;
    private boolean fast;
    private final Runnable hold = () -> fastForward(true);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        FrameLayout root = new FrameLayout(this) {
            @Override
            protected void onLayout(boolean changed, int left, int top, int right, int bottom) {
                super.onLayout(changed, left, top, right, bottom);
                int width = right - left, height = bottom - top;
                int w = Math.min(width, height * 8 / 5), h = w * 5 / 8;
                picture.layout((width - w) / 2, (height - h) / 2, (width + w) / 2, (height + h) / 2);
            }

            @Override
            public boolean dispatchTouchEvent(MotionEvent event) {
                if (settings.getVisibility() == VISIBLE) super.dispatchTouchEvent(event);
                else touch(event);
                return true;
            }
        };
        root.setBackgroundColor(Color.BLACK);
        picture = new SurfaceView(this);
        picture.getHolder().addCallback(this);
        root.addView(picture);
        message = new TextView(this);
        message.setTextColor(Color.WHITE);
        message.setGravity(Gravity.CENTER);
        root.addView(message);
        badge = new TextView(this);
        badge.setText("\u25b6\u25b6");
        badge.setTextColor(Color.WHITE);
        badge.setTextSize(20);
        badge.setShadowLayer(6, 0, 0, Color.BLACK);
        badge.setPadding(32, 16, 32, 16);
        badge.setVisibility(View.GONE);
        root.addView(badge, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END));
        settings = new SettingsMenu(this, () -> showSettings(false), MainActivity::nativeSmooth,
                MainActivity::nativeVolume);
        nativeSmooth(settings.smoothPans());
        root.addView(settings, new FrameLayout.LayoutParams(Math.round(360 * getResources().getDisplayMetrics().density),
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        root.addView(new ScanlineView(this));
        setContentView(root);
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        WindowInsetsController bars = getWindow().getInsetsController();
        if (focused && bars != null) {
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            bars.hide(WindowInsets.Type.systemBars());
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        nativePause(settings.getVisibility() == View.VISIBLE);
        start();
    }

    @Override
    protected void onPause() {
        stopHolding();
        nativePause(true);
        super.onPause();
    }

    /** The back gesture opens and closes the settings. */
    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        showSettings(settings.getVisibility() != View.VISIBLE);
    }

    /** The game stands still while the settings are open. */
    private void showSettings(boolean show) {
        stopHolding(); /* the finger's lift goes to the menu, not to touch() */
        settings.setVisibility(show ? View.VISIBLE : View.GONE);
        nativePause(show);
    }

    private void start() {
        if (!Environment.isExternalStorageManager()) {
            message.setText("Allow access to all files so the CD image can be read, then come back.");
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName())));
            return;
        }
        File game = new File(Environment.getExternalStorageDirectory(), "Policenauts");
        File cue = null;
        File[] found = game.listFiles();
        if (found != null) {
            for (File f : found) {
                if (f.getName().toLowerCase(java.util.Locale.ROOT).endsWith(".cue")) cue = f;
            }
        }
        if (cue == null) {
            message.setText("Copy your CD's .cue file and the .bin files it names to " + game);
            return;
        }
        try {
            copy("floppy");
            copy("font.rom");
        } catch (IOException e) {
            message.setText("Could not unpack the app's files: " + e.getMessage());
            return;
        }
        message.setText("");
        nativeStart(getFilesDir().getPath(), game.getPath(), cue.getPath(), settings.skipIntro());
    }

    /** Copy an asset file or folder into the app's files, where native code can open it. */
    private void copy(String name) throws IOException {
        String[] children = getAssets().list(name);
        File target = new File(getFilesDir(), name);
        if (children != null && children.length > 0) {
            if (!target.isDirectory() && !target.mkdirs()) throw new IOException("cannot create " + target);
            for (String child : children) copy(name + "/" + child);
            return;
        }
        try (InputStream in = getAssets().open(name); OutputStream out = new FileOutputStream(target)) {
            in.transferTo(out);
        }
    }

    /** Tap the game pixel under the finger; outside the picture, the nearest one. */
    private void tap(float x, float y) {
        int gx = (int) ((x - picture.getLeft()) * 640 / Math.max(1, picture.getWidth()));
        int gy = (int) ((y - picture.getTop()) * 400 / Math.max(1, picture.getHeight()));
        nativeTap(Math.max(0, Math.min(639, gx)), Math.max(0, Math.min(399, gy)));
    }

    private void fastForward(boolean on) {
        fast = on;
        nativeFastForward(on);
        badge.setVisibility(on ? View.VISIBLE : View.GONE);
    }

    /** Forget a resting finger, and end the fast-forward it started. */
    private void stopHolding() {
        picture.removeCallbacks(hold);
        if (fast) fastForward(false);
    }

    /** A trackpad: drag to move the cursor, tap to click, tap with two fingers to right-click,
     * rest a finger to fast-forward until it lifts, unless that is turned off. */
    private void touch(MotionEvent event) {
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                downX = lastX = event.getX();
                downY = lastY = event.getY();
                downTime = event.getEventTime();
                dragged = false;
                fingers = 1;
                restX = restY = 0;
                stopHolding();
                if (settings.holdToFastForward()) picture.postDelayed(hold, HOLD_MILLISECONDS);
                break;
            case MotionEvent.ACTION_POINTER_DOWN:
                fingers = Math.max(fingers, event.getPointerCount());
                picture.removeCallbacks(hold);
                break;
            case MotionEvent.ACTION_MOVE: {
                if (fingers > 1 || fast) break;
                float x = event.getX(), y = event.getY();
                int slop = ViewConfiguration.get(this).getScaledTouchSlop();
                if (!dragged && Math.hypot(x - downX, y - downY) < slop) break;
                dragged = true;
                picture.removeCallbacks(hold);
                /* game pixels per screen pixel, times the chosen speed */
                float scale = 640f / Math.max(1, picture.getWidth()) * settings.cursorSpeed();
                restX += (x - lastX) * scale;
                restY += (y - lastY) * scale;
                lastX = x;
                lastY = y;
                int dx = (int) restX, dy = (int) restY;
                restX -= dx;
                restY -= dy;
                if (dx != 0 || dy != 0) nativeMove(dx, dy);
                break;
            }
            case MotionEvent.ACTION_CANCEL:
                stopHolding();
                break;
            case MotionEvent.ACTION_UP:
                stopHolding();
                if (dragged || event.getEventTime() - downTime >= 400) break;
                if (fingers > 1) nativeClick(1);
                else if (settings.tapToPoint()) tap(downX, downY);
                else nativeClick(0);
                break;
            default:
                break;
        }
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        nativeSurface(holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        nativeSurface(holder.getSurface());
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        nativeSurface(null);
    }
}
