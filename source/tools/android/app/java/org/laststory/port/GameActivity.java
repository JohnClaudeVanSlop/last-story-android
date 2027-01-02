package org.laststory.port;

import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.ViewGroup;
import java.io.File;
import android.widget.RelativeLayout;
import org.libsdl.app.SDLActivity;

/** The game: SDL's activity, which loads libmain.so and calls its main() with these arguments. */
public class GameActivity extends SDLActivity {
    private String[] args = {};
    private boolean dark, menus;            // a script's test; with the menus shown too
    private int dimAfter = 60_000, offAfter = 180_000;
    private String test = "";
    private Settings settings;
    private final Handler later = new Handler(Looper.getMainLooper());

    @Override
    protected void onCreate(Bundle state) {
        test = Setup.testName(getIntent().getStringExtra("test"));
        try {
            args = Setup.prepare(this, test);
            settings = Settings.of(this, test);
            Words.use(settings.get("language"));
        } catch (Exception e) {
            Log.e("laststory", "prepare", e);     // the game then says what it does not find
        }
        super.onCreate(state);                                 // loads the libraries
        dark = getIntent().getBooleanExtra("dark", false);
        menus = getIntent().getBooleanExtra("menus", false);
        if (dark) {
            Setup.dark(this);
            dimAfter = getIntent().getIntExtra("dim-after", dimAfter);
            offAfter = getIntent().getIntExtra("off-after", offAfter);
        }
        new Thread(() -> GameFont.load(Card.place(this))).start();
        display();
        slow.start();
        below.begin();
        getSystemService(android.hardware.input.InputManager.class).registerInputDeviceListener(plugged, later);
        touchLook();
        gyroLook();
        if (!Setup.told.isEmpty()) later.postDelayed(() -> sign(12_000, Setup.told), 3000);
    }
    @Override protected void onDestroy() { gyro.run(false); getSystemService(android.hardware.input.InputManager.class).unregisterInputDeviceListener(plugged); below.end(); super.onDestroy(); }

    /** The Duo's Back is a button of its controller, which SDL would take for Select; it opens the menu like any other Back. */
    @Override
    public boolean dispatchKeyEvent(android.view.KeyEvent e) {
        below.used();
        if (pad != null && pad.editing() && e.getKeyCode() != android.view.KeyEvent.KEYCODE_VOLUME_UP && e.getKeyCode() != android.view.KeyEvent.KEYCODE_VOLUME_DOWN) {        // Back or B: done
            if (e.getAction() == android.view.KeyEvent.ACTION_UP && (e.getKeyCode() == android.view.KeyEvent.KEYCODE_BACK || e.getKeyCode() == android.view.KeyEvent.KEYCODE_BUTTON_B)) pad.finish();
            return true;
        }
        if (e.getAction() == android.view.KeyEvent.ACTION_DOWN && (android.view.KeyEvent.isGamepadButton(e.getKeyCode()) || e.isFromSource(android.view.InputDevice.SOURCE_GAMEPAD))) controllerUsed();
        if (e.getKeyCode() == android.view.KeyEvent.KEYCODE_BACK && (e.getSource() & (android.view.InputDevice.SOURCE_GAMEPAD | android.view.InputDevice.SOURCE_JOYSTICK) & ~android.view.InputDevice.SOURCE_CLASS_MASK) != 0) {
            if (e.getAction() == android.view.KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) onNativeKeyDown(android.view.KeyEvent.KEYCODE_BACK);
            else if (e.getAction() == android.view.KeyEvent.ACTION_UP) onNativeKeyUp(android.view.KeyEvent.KEYCODE_BACK);
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    @Override
    public boolean dispatchGenericMotionEvent(android.view.MotionEvent e) {
        axes(e);
        if (pad != null && pad.editing()) return true;
        if (!Panel.ofStick(e)) return super.dispatchGenericMotionEvent(e);         // a pen or a mouse: no other controller, or the icons went and the game said its Remote was gone
        waiting.removeIf(a -> Math.abs(e.getAxisValue(a)) < 0.3f);
        for (int a : new int[] {0, 1, 11, 14, 15, 16}) if (Math.abs(e.getAxisValue(a)) > 0.3f) { below.used(); if (Math.abs(e.getAxisValue(a)) > 0.5f) controllerUsed(); break; }       // the sticks (X, Y, Z, RZ) and the cross
        return super.dispatchGenericMotionEvent(waiting.isEmpty() || !stick(e) ? e : without(e, waiting));
    }
    // ---- the triggers, the cross and the sticks around the menu. A window gets only their changes: a trigger let go inside the menu
    // stayed pressed in the game, and one held there while the menu closed was a shot (29 Dec 2026). So the game sees them all at rest
    // when a page opens, and one that is held when it closes counts again only after it was let go.
    private static final int[] PRESSED = {15, 16, 17, 18, 22, 23};       // HAT_X, HAT_Y, LTRIGGER, RTRIGGER, GAS, BRAKE
    private final java.util.HashSet<Integer> waiting = new java.util.HashSet<>();
    private final java.util.HashMap<Integer, android.view.MotionEvent> axes = new java.util.HashMap<>();        // controller -> its last word
    private static boolean stick(android.view.MotionEvent e) { return e.isFromSource(android.view.InputDevice.SOURCE_JOYSTICK) && e.getActionMasked() == android.view.MotionEvent.ACTION_MOVE; }
    /** From this window, and from a page over it (Panel). */
    void axes(android.view.MotionEvent e) { if (stick(e)) { android.view.MotionEvent was = axes.put(e.getDeviceId(), android.view.MotionEvent.obtain(e)); if (was != null) was.recycle(); } }
    /** The same event with these axes at rest; null: all of them. */
    private static android.view.MotionEvent without(android.view.MotionEvent e, java.util.Set<Integer> some) {
        android.view.MotionEvent.PointerProperties p = new android.view.MotionEvent.PointerProperties(); e.getPointerProperties(0, p);
        android.view.MotionEvent.PointerCoords c = new android.view.MotionEvent.PointerCoords();
        if (some != null) { e.getPointerCoords(0, c); for (int a : some) c.setAxisValue(a, 0); }
        return android.view.MotionEvent.obtain(e.getDownTime(), e.getEventTime(), android.view.MotionEvent.ACTION_MOVE, 1, new android.view.MotionEvent.PointerProperties[] {p},
            new android.view.MotionEvent.PointerCoords[] {c}, e.getMetaState(), e.getButtonState(), e.getXPrecision(), e.getYPrecision(), e.getDeviceId(), e.getEdgeFlags(), e.getSource(), e.getFlags());
    }
    private void pageOpens() { for (android.view.MotionEvent e : axes.values()) super.dispatchGenericMotionEvent(without(e, null)); }
    private void pageCloses() {
        for (android.view.MotionEvent e : axes.values()) for (int a : PRESSED) if (Math.abs(e.getAxisValue(a)) >= 0.3f) waiting.add(a);
        for (android.view.MotionEvent e : axes.values()) super.dispatchGenericMotionEvent(without(e, waiting));
    }
    @Override
    public boolean dispatchTouchEvent(android.view.MotionEvent e) { below.used(); return super.dispatchTouchEvent(e); }

    // ---- the game's program (app.cpp)
    /** Changes a setting in the running game. */
    static native void option(String name, String value);
    /** Loads the game part this device has made (Maker.java); "" if the game is there, else why not. */
    static native String part(String file);
    /** The lower screen's surface, or null: gone (Below.java). */
    static native void below(android.view.Surface s, int w, int h);
    /** The controller on the touch screen: is it there, and what is held (TouchPad.Told). */
    static native void touch(boolean on, int buttons, float lx, float ly, float rx, float ry);
    /** What the game hints at now, while that one is there: 256 its hint for seeking; the lower bits the field + 1 of A's action picture, or 0. */
    static native int prompts();
    /** Where the game is, in its own numbers. */
    static native String place();
    /** What draws in this run: "Vulkan". */
    static native String renderer();
    /** Game frames a second | pictures shown a second | delay in ms | resolution | cutscene, all of the last second. */
    static native String stats();
    /** The last pictures into this folder, while the game goes on. False: another report is on its way. */
    static native boolean pictures(String dir);
    /** One small picture of the screen: "picture" in this folder. */
    static native void onePicture(String dir);
    /** The running game into a file, or back from one (what is now goes to `before` first); snapTold hears how it went. False: another is under way. */
    static native boolean snapSave(String path, String info);
    static native boolean snapLoad(String path, String before, String info);
    /** One line for the slowdown recorder. */
    static native void slowNote(String line);
    /** Empty: no such file, or not one this version can read. */
    static native String snapInfo(String path);

    final Below below = new Below(this);
    boolean dark() { return dark; }
    String test() { return test; }
    Settings settings() { return settings; }
    String version() {
        try { return getPackageManager().getPackageInfo(getPackageName(), 0).versionName; } catch (Exception e) { return "?"; }
    }

    // ---- quick saves and critical moments
    final Saves saves = new Saves(this);
    public void snapTold(String kind, String path, boolean ok, String why) { saves.told(kind, path, ok, why); }

    // ---- the slowdown recorder (Slow.java); the first three from its own thread in the game's program
    final Slow slow = new Slow(this);
    public String slowBegin(String why) { return slow.begin(why); }
    public void slowEnd(String dir, String facts) { slow.end(dir, facts); }
    public void slowBad() { slow.bad(); }
    private volatile boolean inMenu, away;
    /** The game stands still: its menu is open, or the app is not in front. */
    boolean standing() { return inMenu || away; }
    @Override protected void onPause() { away = true; slow.still(true); below.front(false); if (pad != null) pad.letGo(); gyroLook(); super.onPause(); }
    @Override protected void onResume() { super.onResume(); away = false; below.front(true); gyroLook(); if (!inMenu) slow.goesOn(); }
    ViewGroup over() { return mLayout; }
    void openMenu() { onNativeKeyDown(android.view.KeyEvent.KEYCODE_BACK); onNativeKeyUp(android.view.KeyEvent.KEYCODE_BACK); }

    // ---- aiming by moving the device
    final Gyro gyro = new Gyro(this);
    /** How far the device was turned since the last word, in radians: to the left, and up. The game's side takes it only while there is a crosshair. */
    static native void turned(float left, float up);
    private float far(String way) { return Float.parseFloat(settings.get("gyro-" + way)) * (settings.get("gyro-" + way + "-way").equals("reversed") ? -1 : 1); }
    /** As the settings say, and only while the game goes on; from any thread. Not in a script's test: its presses are to do the same every time. */
    void gyroLook() { runOnUiThread(() -> { if (settings != null) gyro.run(settings.yes("gyro") && !inMenu && !away && (test.isEmpty() || Gyro.TELL()), far("side"), far("up")); }); }

    // ---- the controller on the touch screen
    private TouchPad pad;
    private boolean padOn;                      // the game has been told that it is there
    private final android.hardware.input.InputManager.InputDeviceListener plugged = new android.hardware.input.InputManager.InputDeviceListener() {
        @Override public void onInputDeviceAdded(int id) { touchLook(); }
        @Override public void onInputDeviceRemoved(int id) { if (!controller() && pad != null) pad.hide(false); touchLook(); }
        @Override public void onInputDeviceChanged(int id) { touchLook(); }
    };
    private static boolean controller() {
        final int is = android.view.InputDevice.SOURCE_GAMEPAD | android.view.InputDevice.SOURCE_JOYSTICK;
        for (int id : android.view.InputDevice.getDeviceIds()) {
            android.view.InputDevice d = android.view.InputDevice.getDevice(id);
            if (d != null && !d.isVirtual() && (d.getSources() & is) == is) return true;
        }
        return false;
    }
    /** Another controller is in use: with "auto" the icons go, all but the eye. */
    private void controllerUsed() { if (pad != null && !pad.gone() && !pad.editing() && settings != null && settings.get("touch-controller").equals("auto")) pad.hide(true); }
    private String padHow = "";
    /** As the settings say; from any thread. */
    void touchLook() {
        runOnUiThread(() -> {
            if (settings == null || !(mLayout instanceof RelativeLayout)) return;
            String how = settings.get("touch-controller");
            boolean on = !how.equals("off"), edit = pad != null && pad.editing();
            if (on && pad == null) makePad();
            if (pad != null && !edit) {
                pad.look(Float.parseFloat(settings.get("touch-size")), Float.parseFloat(settings.get("touch-strength")));
                pad.sticks(settings.get("touch-sticks").equals("always"));
                pad.dpad(settings.yes("touch-dpad"));
                pad.places(settings.get("touch-places"));
                pad.buzz(settings.yes("touch-vibration"));
            }
            if (pad != null) pad.setVisibility(edit || on && !inMenu ? android.view.View.VISIBLE : android.view.View.GONE);
            if (pad != null && !how.equals(padHow)) pad.hide(false);       // chosen anew: seen again
            padHow = how;
            // The game's own hints are back while the icons are hidden; but with no other controller this one stays connected, or the game stops with its message that the Remote is gone.
            boolean there = on && (!pad.gone() || !controller());
            if (there != padOn) { padOn = there; if (pad != null) pad.letGo(); touch(there, 0, 0, 0, 0, 0); Log.i("laststory", "touch controller: " + (there ? "there" : on ? "hidden" : "off")); }
            later.removeCallbacks(hints);
            if (on && !inMenu) later.post(hints);
        });
    }
    private void makePad() {
        pad = new TouchPad(this, new TouchPad.Told() {
            @Override public void pad(int buttons, float lx, float ly, float rx, float ry) { if (padOn) touch(true, buttons, lx, ly, rx, ry); }
            @Override public void menu() { openMenu(); }
            @Override public void hidden(boolean now) { touchLook(); }
        });
        mLayout.addView(pad, Math.min(1, mLayout.getChildCount()), new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));      // over the game, under the signs
        new Thread(() -> { GameIcons.load(Card.place(this)); pad.postInvalidate(); }).start();
    }
    private final Runnable hints = this::hints;
    private void hints() { pad.hint(prompts()); later.postDelayed(hints, 50); }
    /** The icons are moved about over the standing game; the game's thread waits. */
    private void movePad() {
        final Object done = new Object();
        final boolean[] over = {false};
        runOnUiThread(() -> {
            try {
                if (pad == null) makePad();
                touchLook();
                later.post(() -> {
                    pad.edit(places -> {
                        if (!settings.set("touch-places", places)) sign("The places could not be saved: they last until the game is closed.");
                        Log.i("laststory", "touch controller: places " + places);
                        touchLook();
                        synchronized (done) { over[0] = true; done.notifyAll(); }
                    });
                    touchLook();
                });
            } catch (Exception e) { Log.e("laststory", "moving the icons", e); synchronized (done) { over[0] = true; done.notifyAll(); } }
        });
        synchronized (done) { while (!over[0]) try { done.wait(); } catch (InterruptedException e) { return; } }
    }

    // ---- reports
    void report() {
        File dir = Report.begin(this, Report.folder(this), "report");
        if (dir != null && !pictures(dir.getPath())) sign("Report %1 saved, without pictures.", number(dir));
        else if (dir != null) sign("Report %1: saving the pictures…", number(dir));
    }
    static String number(File dir) { return dir.getName().replaceFirst("^0*(\\d+)-.*", "$1"); }
    /** From the game's program, on its writing thread. */
    static boolean picture(String path, int w, int h, java.nio.ByteBuffer rgba) { return Report.picture(path, w, h, rgba); }
    public void picturesDone(String dir, int n) { if (!dir.contains("/critical/")) sign("Report %1 saved.", number(new File(dir))); }

    /** A button of the port's own (settings: buttons); on the game's drawing thread, so nothing slow here. */
    public void pressed(String what) {
        Log.i("laststory", "pressed: " + what);
        Runnable r = what.equals("report") ? this::report : what.equals("quicksave") ? saves::quickSave : what.equals("quickload") ? saves::quickLoad
            : what.equals("critical") ? saves::criticalMoment : null;
        if (r != null) new Thread(r).start();
    }

    /** Shows a panel made on the screen's thread, and holds the game's thread until it is closed. */
    private interface Make { Panel panel(); }
    private void show(Make make) {
        final Object done = new Object();
        final boolean[] closed = {false};
        runOnUiThread(() -> {
            Panel p = null;
            try {
                pageOpens();
                p = make.panel();
                final Panel q = p;
                q.setOnDismissListener(d -> { q.end(); pageCloses(); synchronized (done) { closed[0] = true; done.notifyAll(); } });
                q.show();
                q.begin();
            } catch (Exception e) {                            // a menu that fails must not hold the game for ever
                Log.e("laststory", "menu", e);
                synchronized (done) { closed[0] = true; done.notifyAll(); }
            }
        });
        synchronized (done) {
            while (!closed[0]) {
                try { done.wait(); } catch (InterruptedException e) { return; }
            }
        }
    }

    /** The pause menu; called from the game's thread. True: quit. */
    public boolean menu() {
        final Menu[] m = {null};
        inMenu = true;
        slow.still(true);
        touchLook();
        gyroLook();
        for (boolean moved = false; ; moved = true) {
            final boolean again = moved;
            m[0] = null;
            show(() -> m[0] = new Menu(this, settings, dark, dimAfter, offAfter, again));
            if (m[0] == null || !m[0].move) break;
            movePad();
        }
        inMenu = false;
        touchLook();
        gyroLook();
        if (!away) slow.goesOn();
        return m[0] != null && m[0].quit;
    }

    /** Is there a card to put the game's files on, or are they on one? */
    boolean card() { return Card.on(this) || Card.folder(this) != null; }

    /** Messages, in place of SDL's; called from the game's thread. */
    @Override
    public int messageboxShowMessageBox(int flags, String title, String message, int[] buttonFlags, int[] buttonIds,
                                        String[] buttonTexts, int[] colors) {
        // in a script's test no message may stay on the screen: it goes to the log, and the first answer is taken
        if (dark && !menus) { Log.e("laststory", "message: " + title + ": " + message); return buttonIds.length > 0 ? buttonIds[0] : 0; }
        final int[] answer = {buttonIds.length > 0 ? buttonIds[0] : 0};   // also what Back means
        final String card = title.equals("A game file is missing") && Card.on(this) ? "\n\n" + Words.of("The game's files are on the SD card. If you took it out, put it back in first.") : "";
        show(() -> new Panel(this, dark, dimAfter, offAfter) {
            {
                page(Words.told(title), Words.told(message) + card, this::dismiss);
                for (int i = 0; i < buttonIds.length; ++i) {
                    final int id = buttonIds[i];
                    row(buttonTexts[i], null, "", by -> { answer[0] = id; dismiss(); });
                }
                mark(0);
            }
        });
        return answer[0];
    }

    // ---- the small display: the game's speed, pictures a second, battery
    private GameText small;
    private int ticks;
    private final Runnable tick = this::tick;
    void display() {
        runOnUiThread(() -> {
            later.removeCallbacks(tick);
            boolean on = settings != null && settings.yes("small-display") && (!dark || menus);
            if (on && small == null && mLayout instanceof RelativeLayout) {
                small = new GameText(this, 13, Look.SOFT, GameFont.PLAINLY);
                RelativeLayout.LayoutParams p = new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                p.addRule(RelativeLayout.ALIGN_PARENT_TOP); p.addRule(RelativeLayout.CENTER_HORIZONTAL);
                mLayout.addView(small, p);
            }
            if (small != null) small.setVisibility(on ? android.view.View.VISIBLE : android.view.View.GONE);
            if (on && small != null) tick();
        });
    }
    private void tick() {
        String[] s = stats().split("\\|");
        android.os.BatteryManager b = getSystemService(android.os.BatteryManager.class);
        if (s.length > 1) small.setText(Words.of("%1 FPS   Game %2", s[1], Math.round(Float.parseFloat(s[0])))
            + (b == null ? "" : Words.of("   Battery %1%", b.getIntProperty(android.os.BatteryManager.BATTERY_PROPERTY_CAPACITY))));
        int k = ticks++ / 60 % 5;                               // a few pixels elsewhere each minute, for the OLED
        small.setTranslationX(k * 3 - 6); small.setTranslationY(k % 3 * 2);
        later.postDelayed(tick, 1000);
    }

    // ---- the graphics did not start
    /** Told by the game's program after five tries; it ends some seconds later. */
    public void noVulkan(String why) {
        Log.w("laststory", "no Vulkan: " + why);
        Driver.noStart(this, why);
        sign(12_000, why.contains("1.3") ? "This device's graphics driver does not have all of Vulkan 1.3, which the game needs. The game closes now.\n(%1)"
            : "The graphics did not start, after five tries. The game closes now: please start it again.\nIf that does not help, restart the device.", why);
    }

    /** Told by the game's program: the chosen driver did not open, the device's own draws. */
    public void driverOff(String why) {
        Log.w("laststory", "driver: not used: " + why);
        if (settings != null) Driver.off(this, settings);
        sign(12_000, "The chosen graphics driver does not work here. The game uses the device's own.\n(%1)", why);
    }
    private java.util.function.Consumer<String> driverTaken;
    /** The file page; then: what there is to say ("": taken). */
    void chooseDriver(java.util.function.Consumer<String> then) {
        driverTaken = then;
        try { startActivityForResult(new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT).addCategory(android.content.Intent.CATEGORY_OPENABLE).setType("*/*"), Driver.FILE); }
        catch (android.content.ActivityNotFoundException e) { then.accept("This device has no page to choose a file with."); }
    }
    private java.util.function.Consumer<String> packsChosen;
    /** The folder page for the add-ons; then: what to tell the player. */
    void choosePacks(java.util.function.Consumer<String> then) {
        packsChosen = then;
        try { startActivityForResult(new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT_TREE), Packs.FOLDER); }
        catch (android.content.ActivityNotFoundException e) { then.accept(Words.of("This device has no page to choose a folder with.")); }
    }
    @Override protected void onActivityResult(int request, int result, android.content.Intent data) {
        super.onActivityResult(request, result, data);
        if (request == Packs.FOLDER) {
            if (result != RESULT_OK || data == null || data.getData() == null || settings == null) return;
            final java.util.function.Consumer<String> say = packsChosen;
            sign(10_000, "Looking through the folder…");
            new Thread(() -> {
                final String s = Packs.choose(this, settings, data.getData());
                runOnUiThread(() -> { if (sign != null) sign.setVisibility(android.view.View.GONE); if (say != null && !isDestroyed()) say.accept(s); });
            }, "packs").start();
            return;
        }
        final java.util.function.Consumer<String> then = driverTaken;
        if (request != Driver.FILE || result != RESULT_OK || data == null || data.getData() == null) return;
        new Thread(() -> {
            String said = "";
            try (java.io.InputStream in = getContentResolver().openInputStream(data.getData())) {
                Driver.take(this, in);
                if (settings != null) settings.set("graphics-driver", "chosen");
            } catch (Driver.Wrong e) { said = e.getMessage(); } catch (java.io.IOException | RuntimeException e) { Log.w("laststory", "driver: " + e); said = "The file could not be read."; }
            final String s = said;
            runOnUiThread(() -> { if (then != null && !isDestroyed()) then.accept(s); });
        }, "driver").start();
    }

    // ---- a short sign over the picture
    private GameText sign;
    /** The English text (Words), and what is put in. */
    void sign(String english, Object... parts) { sign(2500, english, parts); }
    void sign(int ms, String english, Object... parts) {
        final String text = Words.of(english, parts);
        Log.i("laststory", "sign: " + text);
        runOnUiThread(() -> {
            if (sign == null) {
                sign = Look.sign(this);
                RelativeLayout.LayoutParams p = new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                p.addRule(RelativeLayout.ALIGN_PARENT_BOTTOM); p.addRule(RelativeLayout.CENTER_HORIZONTAL); p.bottomMargin = 36;
                if (!(mLayout instanceof RelativeLayout)) { sign = null; return; }
                mLayout.addView(sign, p);
            }
            sign.setText(text);
            sign.setVisibility(android.view.View.VISIBLE);
            later.removeCallbacks(hide);
            later.postDelayed(hide, ms);
        });
    }
    private final Runnable hide = () -> { if (sign != null) sign.setVisibility(android.view.View.GONE); };

    @Override
    public void loadLibraries() {
        super.loadLibraries();
        String why = part(Maker.result(this).getPath());
        if (!why.isEmpty()) throw new UnsatisfiedLinkError("the game part: " + why);
    }

    @Override
    protected String[] getLibraries() {                      // a comparison's app holds an older one too (apk.ps1 -Beside), for tests only
        boolean older = getIntent().getStringExtra("test") != null && "older".equals(getIntent().getStringExtra("lib"));
        return new String[] {"SDL3", older ? "older" : "main"};
    }

    @Override
    protected String[] getArguments() { return args; }
}
