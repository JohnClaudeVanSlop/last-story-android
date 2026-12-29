package org.laststory.port;

import android.app.Presentation;
import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Bundle;
import android.util.Log;
import android.view.Display;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;

/**
 * The lower screen of a device with two (setting "bottom-screen", off at first; BOTTOM_SCREEN.md, step 2): a window of this app's own there,
 * whose surface the game's program draws the party and the map on. As long as it has none, all of the display is on the top screen.
 * The window takes no keys, so that the controller stays with the game, and swallows touches, so that what lies under it is not opened.
 * Everything here runs on the screen's thread.
 */
final class Below implements SurfaceHolder.Callback, DisplayManager.DisplayListener {
    private final GameActivity play;
    private DisplayManager screens;
    private Presentation window;
    private boolean front;                      // the game's page is the one in front
    // An OLED: nobody has pressed anything for two minutes: the lower picture goes to a third of its light, until the next button.
    private final android.os.Handler later = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable dim = () -> shade(true);
    private android.view.View cover;
    private boolean dimmed;
    private long at;                            // when the clock was last set back
    private static long dimAfter() { String s = android.system.Os.getenv("LASTSTORY_BELOWDIM"); return s == null ? 120_000 : Long.parseLong(s) * 1000; }
    private void shade(boolean on) {
        if (on != dimmed) Log.i("laststory", on ? "below: dimmed" : "below: light again");
        dimmed = on;
        if (cover != null) cover.setVisibility(on ? android.view.View.VISIBLE : android.view.View.GONE);
    }
    /** A button, a stick or a touch; the stick says so many times a second. */
    void used() {
        long now = android.os.SystemClock.uptimeMillis();
        if (window == null || !dimmed && now - at < 1000) return;
        at = now;
        if (dimmed) shade(false);
        later.removeCallbacks(dim); later.postDelayed(dim, dimAfter());
    }

    Below(GameActivity play) { this.play = play; }        // (the activity is not ready for questions yet)

    /** The device's own second screen; none if there is none, or if some other screen (a TV) is connected too: the picture is there then. */
    static Display screen(Context c) {
        Display mine = null;
        for (Display d : c.getSystemService(DisplayManager.class).getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION)) {
            if (!d.getName().startsWith("Built-in")) return null;
            Display top = c.getDisplay();
            if (mine == null && (top == null || top.getDisplayId() != d.getDisplayId())) mine = d;
        }
        return mine;
    }
    private boolean wanted() {
        return front && (play.settings() != null && play.settings().yes("bottom-screen") || "1".equals(android.system.Os.getenv("LASTSTORY_BELOW")));
    }

    void begin() { screens = play.getSystemService(DisplayManager.class); screens.registerDisplayListener(this, null); }
    void end() { if (screens != null) screens.unregisterDisplayListener(this); front = false; look(); }
    void front(boolean on) { front = on; look(); }
    void look() {
        Display d = wanted() ? screen(play) : null;
        if (d != null && d.getState() == Display.STATE_OFF) d = null;
        if (window != null && (d == null || window.getDisplay().getDisplayId() != d.getDisplayId())) close();
        if (d != null && window == null) open(d);
    }
    private void close() {
        Presentation w = window;
        window = null;
        later.removeCallbacks(dim); dimmed = false; cover = null;
        try { w.dismiss(); } catch (Exception e) { Log.w("laststory", "below: " + e); }
        GameActivity.below(null, 0, 0);
        Log.i("laststory", "below: closed");
    }
    private void open(Display d) {
        try {
            window = new Presentation(play, d, android.R.style.Theme_DeviceDefault_NoActionBar_Fullscreen) {
                @Override protected void onCreate(Bundle state) {
                    super.onCreate(state);
                    Window w = getWindow();
                    w.setGravity(Gravity.FILL);
                    w.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN);
                    w.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(0xFF080808));
                    WindowManager.LayoutParams p = w.getAttributes();
                    p.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
                    p.setFitInsetsTypes(0);
                    w.setAttributes(p);
                    if (play.dark()) Setup.dark(w);
                    SurfaceView v = new SurfaceView(getContext());
                    v.getHolder().addCallback(Below.this);
                    v.setOnTouchListener((x, e) -> { used(); return true; });
                    android.widget.FrameLayout all = new android.widget.FrameLayout(getContext());
                    all.addView(v);
                    cover = new android.view.View(getContext());
                    cover.setBackgroundColor(0xAA000000);
                    cover.setVisibility(android.view.View.GONE);
                    all.addView(cover);
                    setContentView(all, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                    if (w.getInsetsController() != null) w.getInsetsController().hide(WindowInsets.Type.systemBars());
                }
            };
            window.setCancelable(false);
            window.setOnDismissListener(x -> { if (window == x) { window = null; GameActivity.below(null, 0, 0); } });      // Android closes it when its screen goes
            window.show();
            at = 0; used();
            Log.i("laststory", "below: open on display " + d.getDisplayId() + ", state " + d.getState());
        } catch (Exception e) {                                    // then everything stays on the top screen
            Log.w("laststory", "below: no window: " + e);
            window = null;
        }
    }

    @Override public void surfaceCreated(SurfaceHolder h) { }
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int hh) {
        if (window != null) GameActivity.below(h.getSurface(), w, hh);
        Log.i("laststory", "below: " + w + " x " + hh);
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) { GameActivity.below(null, 0, 0); }

    @Override public void onDisplayAdded(int id) { look(); }
    @Override public void onDisplayRemoved(int id) { look(); }
    @Override public void onDisplayChanged(int id) { look(); }
}
