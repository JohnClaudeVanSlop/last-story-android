package org.laststory.port;

import android.app.Activity;
import android.app.Dialog;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import java.util.ArrayList;
import java.util.List;

/**
 * A page of rows over the standing game, for the pause menu and messages: by touch, by the cross, a stick and the
 * buttons. It is laid out like the game's shop and looks like its logo (Look): a heading, the rows on the left, words in a frame on the right, and
 * at the foot what the marked row does. The marked row is kept here, not by Android's focus, which a touch takes away. The screen is an OLED:
 * after a minute without a button the picture goes nearly black, after three Android may switch the screen off.
 * The first button or touch then only brings it back.
 */
class Panel extends Dialog {
    private static final float BEHIND = 0.5f;   // how much darker the game is behind the page
    /** For a page that wants an answer: B does nothing, and is not offered. */
    static final Runnable STAY = () -> { };

    /** What a row does: pressed (A, a tap), or its value one on (right) or back (left). */
    interface Do { void run(int by); }
    static final class Row { View box; GameText name, value; Do act; boolean turns; String about = ""; }

    protected final Activity game;
    protected final boolean dark;               // a script's test: lowest brightness
    private final int dimAfter, offAfter;
    private final Handler later = new Handler(Looper.getMainLooper());
    private final Runnable dim = this::dim, off = this::off;
    private boolean dimmed, swallow, kept;
    private final java.util.HashSet<Integer> held = new java.util.HashSet<>();   // keys pressed while this panel had them
    /** The key that says yes, and the one that goes back: A and B, or swapped, as they were when the panel opened. */
    protected int yes = KeyEvent.KEYCODE_BUTTON_A, no = KeyEvent.KEYCODE_BUTTON_B;

    protected final List<Row> rows = new ArrayList<>();
    protected int at;
    private LinearLayout list;
    private Look.Title title;
    private GameText words, about;
    private Look.Hint yesHint, noHint;
    private ScrollView scroll;
    protected Runnable back = this::dismiss;    // what B and Android's Back do on this page
    private final float dp;

    Panel(Activity game, boolean dark, int dimAfter, int offAfter) {
        super(game, android.R.style.Theme_DeviceDefault_NoActionBar);
        this.game = game; this.dark = dark; this.dimAfter = dimAfter; this.offAfter = offAfter;
        dp = game.getResources().getDisplayMetrics().density;
        setCancelable(false);
        LinearLayout all = new LinearLayout(game);
        all.setOrientation(LinearLayout.VERTICAL);
        all.setBackground(Look.shade(dp));
        title = new Look.Title(game);
        LinearLayout.LayoutParams t = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        t.leftMargin = px(16); t.topMargin = px(6);
        all.addView(title, t);

        LinearLayout middle = new LinearLayout(game);
        middle.setOrientation(LinearLayout.HORIZONTAL);
        list = new LinearLayout(game); list.setOrientation(LinearLayout.VERTICAL);
        scroll = new ScrollView(game); scroll.addView(list); scroll.setFocusable(false);
        scroll.setVerticalFadingEdgeEnabled(true); scroll.setFadingEdgeLength(px(18));
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 62);
        l.leftMargin = px(24);
        middle.addView(scroll, l);
        words = new GameText(game, 14, Look.TEXT, GameFont.PLAINLY);
        words.setBackground(Look.box(dp, true));
        words.setPadding(px(14), px(10), px(22), px(12 + Look.VINE));
        ScrollView side = new ScrollView(game); side.addView(words); side.setFocusable(false);     // (a long message still fits)
        LinearLayout.LayoutParams s = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 38);
        s.leftMargin = px(18); s.rightMargin = px(14); s.topMargin = px(4);
        middle.addView(side, s);
        LinearLayout.LayoutParams m = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1);
        m.topMargin = px(2);
        all.addView(middle, m);

        LinearLayout foot = new LinearLayout(game);
        foot.setOrientation(LinearLayout.HORIZONTAL); foot.setGravity(Gravity.CENTER_VERTICAL);
        foot.setBackground(Look.foot(dp));
        foot.setPadding(px(28), px(7), px(20), px(7));
        about = new GameText(game, 14, Look.TEXT, GameFont.PLAINLY); about.setMinLines(3);
        foot.addView(about, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        LinearLayout hints = new LinearLayout(game);
        hints.setOrientation(LinearLayout.VERTICAL);
        yesHint = new Look.Hint(game); noHint = new Look.Hint(game);
        hints.addView(yesHint); hints.addView(noHint);
        LinearLayout.LayoutParams h = new LinearLayout.LayoutParams(px(86), ViewGroup.LayoutParams.WRAP_CONTENT);
        h.leftMargin = px(16);
        foot.addView(hints, h);
        all.addView(foot);
        setContentView(all);
        Window w = getWindow();
        w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        w.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        w.setTitle("THE LAST STORY");            // the tests' guard looks for a window of the game's by this name
        w.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
        w.setDimAmount(BEHIND);
        w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        if (dark) Setup.dark(w);
    }
    protected int px(float d) { return Math.round(d * dp); }
    // ---- a page
    protected void page(String name, String text, Runnable goBack) {
        title.setText(Words.of(name));
        words.setText(Words.of(text)); words.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
        list.removeAllViews(); rows.clear(); at = 0; back = goBack; scroll.scrollTo(0, 0);
        about.setText("");
        Log.i("laststory", "menu: page " + name);
    }
    /** value null: a row that is only pressed. */
    protected Row row(String name, String value, String more, Do act) {
        Row r = new Row();
        LinearLayout box = new LinearLayout(game);
        box.setOrientation(LinearLayout.HORIZONTAL); box.setGravity(Gravity.CENTER_VERTICAL);
        box.setPadding(px(12), px(4), px(12), px(4)); box.setMinimumHeight(px(39));       // seven fit on a page
        r.name = new GameText(game, 19, Look.TEXT, GameFont.CAPS); r.value = new GameText(game, 16, Look.VALUE, GameFont.CAPS); if (value != null) r.value.turns(); r.box = box; r.act = act; r.about = Words.of(more); r.turns = value != null;
        r.name.setText(Words.of(name));
        box.addView(r.name, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        LinearLayout.LayoutParams v = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        v.leftMargin = px(12);
        box.addView(r.value, v);
        value(r, value);
        final int me = rows.size();
        box.setOnClickListener(x -> { mark(me); press(1); });
        box.setFocusable(false);
        rows.add(r); list.addView(box);
        return r;
    }
    /** A small picture at the row's left, read on a thread of its own. */
    protected void picture(Row r, java.io.File jpg) {
        ImageView v = new ImageView(game);
        v.setBackground(Look.box(dp, false)); v.setPadding(px(2), px(2), px(2), px(2));
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(px(100), px(57));
        p.rightMargin = px(12);
        ((LinearLayout) r.box).addView(v, 0, p);
        PICTURES.execute(() -> {
            android.graphics.Bitmap b = android.graphics.BitmapFactory.decodeFile(jpg.getPath());
            if (b != null) game.runOnUiThread(() -> v.setImageBitmap(b));
        });
    }
    private static final java.util.concurrent.ExecutorService PICTURES = java.util.concurrent.Executors.newSingleThreadExecutor();
    protected void value(Row r, String v) { r.value.setText(Words.of(v)); }
    /** Free words among the rows, not to be marked. */
    protected void note(String text) { GameText t = new GameText(game, 15, Look.SOFT, GameFont.PLAINLY); t.setText(Words.of(text)); t.setPadding(px(12), px(8), px(12), px(8)); list.addView(t); }
    protected void mark(int i) {
        if (rows.isEmpty()) return;
        at = Math.floorMod(i, rows.size());
        for (int k = 0; k < rows.size(); ++k) { Row o = rows.get(k); o.box.setBackground(k == at ? Look.bar(dp) : null); o.name.lit(k == at); o.value.lit(k == at); }
        Row r = rows.get(at);
        about.setText(r.about);
        yesHint.set(yes == KeyEvent.KEYCODE_BUTTON_A ? "A" : "B", Words.of(r.turns ? "Change" : "Select"));
        noHint.set(no == KeyEvent.KEYCODE_BUTTON_B ? "B" : "A", Words.of("Back")); noHint.setVisibility(back == STAY ? View.INVISIBLE : View.VISIBLE);
        scroll.post(() -> {
            int top = r.box.getTop(), low = r.box.getBottom(), y = scroll.getScrollY(), h = scroll.getHeight();
            if (top < y) scroll.smoothScrollTo(0, Math.max(0, top - px(20)));
            else if (low > y + h) scroll.smoothScrollTo(0, low - h + px(20));
        });
    }
    protected void press(int by) {
        if (rows.isEmpty()) return;
        Row r = rows.get(at);
        if (r.act != null) r.act.run(by);
    }

    // ---- the OLED's rest
    void begin() {
        kept = (game.getWindow().getAttributes().flags & WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) != 0;
        again();
    }
    void end() { later.removeCallbacksAndMessages(null); keep(kept); }
    private void again() {
        later.removeCallbacks(dim); later.removeCallbacks(off);
        later.postDelayed(dim, dimAfter); later.postDelayed(off, offAfter);
    }
    private void keep(boolean on) {
        Window w = game.getWindow();
        if (on) w.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else w.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }
    private void look(float light, float behind, float self) {
        Window w = getWindow();
        WindowManager.LayoutParams p = w.getAttributes();
        p.screenBrightness = light;
        p.dimAmount = behind;
        w.setAttributes(p);
        w.getDecorView().setAlpha(self);
    }
    private void dim() {
        dimmed = true;
        look(WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_OFF, 0.98f, 0.15f);
        Log.i("laststory", "menu: dimmed");
    }
    private void off() { keep(false); Log.i("laststory", "menu: the screen may go off"); }
    /** True: this one only woke the picture. */
    private boolean woke(boolean down) {
        if (down) {
            again();
            if (dimmed) {
                dimmed = false; swallow = true;
                keep(kept);
                look(dark ? WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_OFF : WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE, BEHIND, 1);
                Log.i("laststory", "menu: back");
            }
        }
        boolean s = swallow;
        if (!down) swallow = false;
        return s;
    }

    // ---- buttons and touch
    /** For a page that waits for a button itself (Button Mapping); true: taken. */
    protected boolean caught(KeyEvent e) { return false; }
    protected boolean caught(MotionEvent e) { return false; }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        final int k = e.getKeyCode();
        if (k == KeyEvent.KEYCODE_VOLUME_UP || k == KeyEvent.KEYCODE_VOLUME_DOWN || k == KeyEvent.KEYCODE_VOLUME_MUTE) return super.dispatchKeyEvent(e);
        final boolean down = e.getAction() == KeyEvent.ACTION_DOWN;
        // A key pressed before this panel was there (the Back that opened it) is let go here: that is no press of ours.
        if (down) { if (e.getRepeatCount() == 0) held.add(k); } else if (!held.remove(k)) return true;
        if (woke(down)) return true;
        if (caught(e)) return true;
        if (down) switch (k) {
            case KeyEvent.KEYCODE_DPAD_UP: mark(at - 1); return true;
            case KeyEvent.KEYCODE_DPAD_DOWN: mark(at + 1); return true;
            case KeyEvent.KEYCODE_DPAD_LEFT: turn(-1); return true;
            case KeyEvent.KEYCODE_DPAD_RIGHT: turn(1); return true;
        } else if (!e.isCanceled()) {            // on letting go, so that the game never sees half a press
            if (k == yes || k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER) press(1);
            else if (k == no || k == KeyEvent.KEYCODE_BACK) back.run();
        }
        return true;
    }
    private void turn(int by) { if (!rows.isEmpty() && rows.get(at).turns) press(by); }

    private int way;                            // the direction held: 1 up, 2 down, 3 left, 4 right
    private final Runnable repeat = this::step;
    private void step() {
        switch (way) { case 1: mark(at - 1); break; case 2: mark(at + 1); break; case 3: turn(-1); break; case 4: turn(1); break; default: return; }
        later.postDelayed(repeat, 160);
    }
    /** Of a stick, a cross or a trigger. A pen or a mouse over the screen sends such events too, with its place on the screen as X and Y: on a phone
     *  with a built-in pen that was a stick held for ever, and the settings went round by themselves (1 Jan 2027). */
    static boolean ofStick(MotionEvent e) { return e.isFromSource(android.view.InputDevice.SOURCE_CLASS_JOYSTICK); }
    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (!ofStick(e)) return super.dispatchGenericMotionEvent(e);
        if (game instanceof GameActivity) ((GameActivity) game).axes(e);
        float x = e.getAxisValue(MotionEvent.AXIS_HAT_X), y = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        if (x == 0 && y == 0) { x = e.getAxisValue(MotionEvent.AXIS_X); y = e.getAxisValue(MotionEvent.AXIS_Y); }
        int now = Math.max(Math.abs(x), Math.abs(y)) < 0.6f ? 0 : Math.abs(y) >= Math.abs(x) ? (y < 0 ? 1 : 2) : (x < 0 ? 3 : 4);
        boolean trigger = Math.max(e.getAxisValue(MotionEvent.AXIS_GAS), e.getAxisValue(MotionEvent.AXIS_BRAKE)) > 0.5f;
        if (now != 0 || trigger) { if (woke(true)) { way = now; return true; } } else swallow = false;
        if (caught(e)) return true;
        if (now != way) {
            way = now;
            later.removeCallbacks(repeat);
            if (now != 0) { step(); later.removeCallbacks(repeat); later.postDelayed(repeat, 420); }
        }
        return true;
    }
    @Override public boolean dispatchTouchEvent(MotionEvent e) {
        int a = e.getActionMasked();
        return woke(a != MotionEvent.ACTION_UP && a != MotionEvent.ACTION_CANCEL) || super.dispatchTouchEvent(e);
    }
}
