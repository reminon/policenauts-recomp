package org.policenauts.pc98;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.function.Consumer;
import java.util.function.IntConsumer;

/** The settings panel. It sits inside the activity, so the scanlines cover it too.
 * A new setting is one more row here, kept in the same preferences. It scrolls
 * when the screen is too low for all of them. */
final class SettingsMenu extends ScrollView {
    private static final String CURSOR_SPEED = "cursorSpeed"; /* percent */
    private static final String SKIP_INTRO = "skipIntro";
    private static final String SMOOTH_PANS = "smoothPans";
    private static final String HOLD_FAST_FORWARD = "holdFastForward";
    private static final String TAP_TO_POINT = "tapToPoint";
    private static final String VOICE_VOLUME = "voiceVolume"; /* percent */
    private static final String MUSIC_VOLUME = "musicVolume"; /* percent */
    private static final int SLOWEST = 25, FASTEST = 300, STEP = 5;

    private final SharedPreferences preferences;
    private final LinearLayout rows;

    /** Both volumes, as percentages. */
    interface Volumes {
        void set(int voice, int music);
    }

    SettingsMenu(Context context, Runnable close, Consumer<Boolean> smooth, Volumes volumes) {
        super(context);
        preferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        setBackgroundColor(Color.rgb(16, 16, 24));
        setClickable(true);
        setVisibility(GONE);
        rows = new LinearLayout(context);
        rows.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        rows.setPadding(pad, pad, pad, pad);
        addView(rows);

        rows.addView(text("Settings", 22));
        slider("Cursor speed", CURSOR_SPEED, SLOWEST, FASTEST, value -> {
        });
        Runnable volume = () -> volumes.set(preferences.getInt(VOICE_VOLUME, 100),
                preferences.getInt(MUSIC_VOLUME, 100));
        slider("Voice", VOICE_VOLUME, 0, 100, value -> volume.run());
        slider("Music", MUSIC_VOLUME, 0, 100, value -> volume.run());
        volume.run();
        CheckBox tap = new CheckBox(context);
        tap.setText("Tap to point. The cursor goes where you tap.");
        tap.setTextColor(Color.WHITE);
        tap.setChecked(tapToPoint());
        tap.setOnCheckedChangeListener((view, on) -> preferences.edit().putBoolean(TAP_TO_POINT, on).apply());
        rows.addView(tap);
        CheckBox skip = new CheckBox(context);
        skip.setText("Skip intro (next launch). Saves load from システム, ロード.");
        skip.setTextColor(Color.WHITE);
        skip.setChecked(skipIntro());
        skip.setOnCheckedChangeListener((view, on) -> preferences.edit().putBoolean(SKIP_INTRO, on).apply());
        rows.addView(skip);
        CheckBox pans = new CheckBox(context);
        pans.setText("Smooth pans");
        pans.setTextColor(Color.WHITE);
        pans.setChecked(smoothPans());
        pans.setOnCheckedChangeListener((view, on) -> {
            preferences.edit().putBoolean(SMOOTH_PANS, on).apply();
            smooth.accept(on);
        });
        rows.addView(pans);
        CheckBox hold = new CheckBox(context);
        hold.setText("Fast-forward. Rest a finger on the screen.");
        hold.setTextColor(Color.WHITE);
        hold.setChecked(holdToFastForward());
        hold.setOnCheckedChangeListener((view, on) -> preferences.edit().putBoolean(HOLD_FAST_FORWARD, on).apply());
        rows.addView(hold);
        Button done = new Button(context);
        done.setText("Close");
        done.setOnClickListener(v -> close.run());
        rows.addView(done);
    }

    /** A labelled slider over a stored percentage; changed hears each new value. */
    private void slider(String name, String key, int low, int high, IntConsumer changed) {
        TextView label = text("", 16);
        rows.addView(label);
        SeekBar bar = new SeekBar(getContext());
        int value = Math.max(low, Math.min(high, preferences.getInt(key, 100)));
        label.setText(name + ": " + value + "%");
        bar.setMax((high - low) / STEP);
        bar.setProgress((value - low) / STEP);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                int now = low + progress * STEP;
                label.setText(name + ": " + now + "%");
                preferences.edit().putInt(key, now).apply();
                changed.accept(now);
            }

            @Override
            public void onStartTrackingTouch(SeekBar seekBar) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
            }
        });
        rows.addView(bar);
    }

    /** How far the cursor moves for a drag, as a factor of the finger's own movement. */
    float cursorSpeed() {
        return preferences.getInt(CURSOR_SPEED, 100) / 100f;
    }

    /** Whether a launch starts past the opening, at a new game's prologue. */
    boolean skipIntro() {
        return preferences.getBoolean(SKIP_INTRO, false);
    }

    boolean tapToPoint() {
        return preferences.getBoolean(TAP_TO_POINT, true);
    }

    /** Whether a resting finger fast-forwards. */
    boolean holdToFastForward() {
        return preferences.getBoolean(HOLD_FAST_FORWARD, true);
    }

    boolean smoothPans() {
        return preferences.getBoolean(SMOOTH_PANS, false);
    }

    private TextView text(String value, int size) {
        TextView view = new TextView(getContext());
        view.setText(value);
        view.setTextColor(Color.WHITE);
        view.setTextSize(size);
        return view;
    }
}
