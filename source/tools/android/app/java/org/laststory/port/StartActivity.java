package org.laststory.port;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import java.io.File;

/**
 * What the player starts: looks whether the graphics and the game's files are
 * there, says in words what is missing, and else starts the game.
 * status.txt in the app's folder says the same for the copying script.
 */
public class StartActivity extends Activity {
    private GameText text, again, speed, licences;
    private boolean dark;       // started by the script: lowest brightness, and nothing but black here
    private boolean checkOnly;  // only looks for the files (status.txt), does not start the game

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (!isTaskRoot()) { finish(); return; }               // the game runs already, under this: back to it
        dark = getIntent().getBooleanExtra("dark", false);
        checkOnly = getIntent().getBooleanExtra("check", false);
        if (dark) {
            Setup.dark(this);
            getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        }
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        box.setPadding(2 * pad, pad, 2 * pad, pad);
        float dp = getResources().getDisplayMetrics().density;
        Look.Title title = new Look.Title(this);
        title.setText("The Last Story");
        box.addView(title, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        text = new GameText(this, 18, Look.TEXT, GameFont.PLAINLY);
        text.setPadding(0, pad / 2, 0, 0);
        again = new GameText(this, 19, Look.TEXT, GameFont.CAPS).lit(true);
        again.setText("Check again");
        again.setBackground(Look.bar(dp));
        again.setPadding(pad, pad / 3, pad, pad / 3);
        again.setFocusable(true);                                   // (A or Enter presses it, as a tap does)
        again.setVisibility(View.INVISIBLE);
        again.setOnClickListener(v -> look());
        box.addView(text);
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        p.topMargin = pad;
        box.addView(again, p);
        speed = new GameText(this, 17, Look.TEXT, GameFont.CAPS);           // how the game is built: the player's choice, also while it builds
        speed.setPadding(pad, pad / 3, pad, pad / 3);
        speed.setFocusable(true);
        speed.setVisibility(View.GONE);
        speed.setOnClickListener(v -> { Maker.gentle = !Maker.gentle; new Settings(new File(Setup.home(this), "settings.txt")).set("gentle-build", Maker.gentle ? "yes" : "no"); speed(); });
        LinearLayout.LayoutParams q = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        q.topMargin = pad / 2;
        box.addView(speed, q);
        final ScrollView all = new ScrollView(this);
        all.setDefaultFocusHighlightEnabled(false);                 // (without a button the page itself is chosen: not to be shown in grey)
        licences = new GameText(this, 14, Look.TEXT, GameFont.PLAINLY);
        licences.setText("Licences");
        licences.setPadding(pad, pad / 2, pad, pad / 2);
        licences.setFocusable(true);
        licences.setVisibility(View.GONE);
        licences.setOnClickListener(v -> {
            try (java.io.InputStream in = getAssets().open("notices.txt")) { text.setText(new String(in.readAllBytes(), java.nio.charset.StandardCharsets.UTF_8)); licences.setVisibility(View.GONE); all.requestFocus(); all.post(() -> all.scrollTo(0, 0)); }
            catch (java.io.IOException e) { android.util.Log.w("laststory", "no notices: " + e); }
        });
        box.addView(licences, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        all.setFillViewport(true);
        all.setBackgroundColor(Color.BLACK);
        all.addView(box);
        if (dark && !getIntent().getBooleanExtra("menus", false)) box.setVisibility(View.INVISIBLE);
        setContentView(all);
        if (getIntent().getBooleanExtra("make", false) && getPackageName().endsWith(".test")) { make(); return; }
        look();
    }
    /** The test app's trial (kittest.ps1): builds the game part from the disc copy made/disc.rvz, or without one from what lies in made/src. */
    private void make() {
        new Thread(() -> {
            Maker m = new Maker(this, line -> { Setup.write(new File(Setup.home(this), "status.txt"), line + "\n"); runOnUiThread(() -> text.setText(line)); });
            m.jobs = getIntent().getIntExtra("jobs", m.jobs);
            File there = new File(Setup.home(this), "made"), image = new File(there, "disc.rvz");
            try {
                if (image.exists()) try (android.os.ParcelFileDescriptor f = android.os.ParcelFileDescriptor.open(image, android.os.ParcelFileDescriptor.MODE_READ_ONLY)) { m.all(f, new File(there, "game")); }
                else m.compile(new File(there, "src"));
            }
            catch (Exception e) { say("make-failed " + e.getMessage(), "It could not be built:\n\n" + e.getMessage()); }
        }, "make").start();
    }

    // ---- the app without the game: it takes it from the player's own disc copy
    private static StartActivity shown;                    // the page that tells how far it is
    private static boolean making;                         // it goes on while the page is made anew
    private static String far = "";
    private static final String COPY = "disc-copy.txt";    // which file was chosen, to go on with after a break
    private void speed() { speed.setText(Maker.gentle ? "Build speed: gentle (cooler, takes longer)" : "Build speed: fast (gets warm)"); speed.setVisibility(View.VISIBLE); }
    private void offer(String before, boolean files) {
        if (!making) Maker.gentle = new Settings(new File(Setup.home(this), "settings.txt")).yes("gentle-build");
        long free = new android.os.StatFs(Setup.home(this).getPath()).getAvailableBytes();
        boolean had = new File(Setup.home(this), COPY).exists();
        runOnUiThread(() -> {
            text.setText(files ? before + "The game's files are all here. Its program has to be built, once for this version of the app; the disc copy is not needed for it.\n\nThis takes about a quarter of an hour on a fast device. Best on the charger, with this page open. If it is broken off, it goes on where it was.\n\nThe device gets warm while it builds; if it gets too hot, press Build speed for a gentler build, now or while it builds."
                : before + "This app holds none of the game's code, pictures, music or text. It needs a copy of your own disc: the European version (SLSP01), as .rvz file on this device. "
                + "It takes the game out of it and builds its own program from it, here on the device. Nothing is sent anywhere.\n\n"
                + "So far the app was only tested on the Retroid Pocket Duo and the Retroid Pocket 6. Other devices may work or not.\n\n"
                + "This happens once and takes a while, about a quarter of an hour on a fast device. It needs 7 GB of free space (free now: " + free / 1000000000 + " GB). Best on the charger, with this page open. "
                + "If it is broken off, it goes on where it was.\n\nThe device gets warm while it builds; if it gets too hot, press Build speed for a gentler build, now or while it builds.");
            again.setText(files || had ? "Go on" : "Choose the disc copy");
            again.setOnClickListener(v -> { if (files || had) goOn(); else choose(); });
            again.setVisibility(View.VISIBLE);
            licences.setVisibility(View.VISIBLE);
            speed();
            again.requestFocus();
        });
    }
    private void choose() {
        try { startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), 1); }
        catch (android.content.ActivityNotFoundException e) { text.setText("This device has no page to choose a file with."); }
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != 1 || result != RESULT_OK || data == null || data.getData() == null) return;
        try { getContentResolver().takePersistableUriPermission(data.getData(), Intent.FLAG_GRANT_READ_URI_PERMISSION); } catch (SecurityException e) { android.util.Log.w("laststory", "not kept: " + e); }
        Setup.write(new File(Setup.home(this), COPY), data.getData() + "\n");
        goOn();
    }
    private static boolean whole(Context c) { try { return Setup.check(c).ok(); } catch (java.io.IOException e) { return false; } }
    private void goOn() {
        again.setVisibility(View.INVISIBLE);
        licences.setVisibility(View.GONE);
        speed();
        getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (making) { text.setText(far); return; }
        making = true;
        final Context app = getApplicationContext();
        final File home = Setup.home(this), copy = new File(home, COPY);
        new Thread(() -> {
            String wrong = null;
            boolean files = whole(app);
            try (android.os.ParcelFileDescriptor f = files ? null : app.getContentResolver().openFileDescriptor(android.net.Uri.parse(Setup.lines(new java.io.FileInputStream(copy)).get(0)), "r")) {
                new Maker(app, line -> { Setup.write(new File(home, "status.txt"), line + "\n"); far = inWords(line); StartActivity s = shown; if (s != null) s.runOnUiThread(() -> s.text.setText(far)); }).all(f, new File(home, "game"));
            } catch (Exception e) {
                android.util.Log.e("laststory", "making", e);
                String m = "" + e.getMessage(); int at = m.indexOf("wrong: ");
                wrong = at >= 0 ? m.substring(at + 7).trim() : e instanceof java.io.FileNotFoundException || e instanceof SecurityException ? "The disc copy is not there any more." : m;
                if (at >= 0 || e instanceof java.io.FileNotFoundException || e instanceof SecurityException) copy.delete();       // another one must be chosen
                Setup.write(new File(home, "status.txt"), "make-failed " + m.replace('\n', ' ') + "\n");
            }
            making = false;
            StartActivity s = shown;
            if (s == null) return;
            if (wrong == null) s.runOnUiThread(s::fresh); else s.offer("It stopped: " + wrong + "\n\n", whole(app));
        }, "make").start();
    }
    private void fresh() { speed.setVisibility(View.GONE); again.setText("Check again"); again.setOnClickListener(v -> look()); look(); }
    /** What Maker says, for the player. */
    static String inWords(String line) {
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("(\\d+)(?: MB)? of (\\d+)").matcher(line);
        String part = m.find() ? "\n\n" + 100 * Long.parseLong(m.group(1)) / Math.max(1, Long.parseLong(m.group(2))) + " %" : "";
        String step = line.startsWith("unpacking") ? "Step 1 of 3: taking the game out of your disc copy" : line.startsWith("translating") ? "Step 2 of 3: translating the game's program. This part shows no progress; it takes some minutes."
            : line.startsWith("making") && !part.isEmpty() ? "Step 3 of 3: building the program for this device" : line.startsWith("made") ? "Done." : "Getting ready…";
        return step + part;
    }
    @Override protected void onStart() { super.onStart(); shown = this; }
    @Override protected void onDestroy() { if (shown == this) shown = null; super.onDestroy(); }

    private void say(String status, String words) {
        File home = Setup.home(this);
        if (home != null) Setup.write(new File(home, "status.txt"), status + "\n");
        runOnUiThread(() -> {
            text.setText(words);
            again.setVisibility(View.VISIBLE);
            again.requestFocus();
        });
    }

    private void look() {
        again.setVisibility(View.INVISIBLE);
        text.setText("Looking for the game's files…");
        new Thread(() -> {
            GameFont.load(Setup.home(this));
            try {
                check();
            } catch (Exception e) {
                say("error " + e, "The start failed:\n\n" + e);
            }
        }).start();
    }

    private void check() throws Exception {
        if (Setup.home(this) == null) {
            say("no-storage", "The device's storage is not available. Try again in a moment.");
            return;
        }
        // no device is turned away (the user, 29 Dec 2026): what may go wrong is said before the long build; GameActivity.noVulkan tells it if it does
        String warn = "", lacks = "";
        if (!getPackageManager().hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x403000))
            warn += "Warning: this device does not report Vulkan 1.3, which the game's graphics need. It will probably not start here, but you can try.\n\n";
        try { lacks = Setup.lacks(new String(java.nio.file.Files.readAllBytes(new File("/proc/cpuinfo").toPath()))); } catch (java.io.IOException e) { android.util.Log.w("laststory", "cpuinfo: " + e); }
        if (!lacks.isEmpty()) warn += "Warning: this device's processor is older than what the app was built for. The game may close by itself, but you can try.\n\n";
        if (making) { runOnUiThread(this::goOn); return; }
        Setup.Check r = Setup.check(this);
        if (Maker.kit(this) && !(r.ok() && Maker.current(this))) {
            Setup.write(new File(Setup.home(this), "status.txt"), "no-game\n");
            long free = new android.os.StatFs(Setup.home(this).getPath()).getAvailableBytes();
            if (!new File(Setup.home(this), "game-files.txt").exists() && free < 7000000000L) {
                say("no-room", "There is not enough free space: the game needs 7 GB, and " + free / 1000000000 + " GB are free. Make some room, then check again.");
                return;
            }
            android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
            getSystemService(android.app.ActivityManager.class).getMemoryInfo(m);
            if (m.totalMem < 5500000000L) warn += "Warning: this device has little memory. It may not be enough to build the game; close all other apps first.\n\n";
            offer(warn, r.ok());
            return;
        }
        if (!r.ok()) {
            say("missing " + r.missing + " wrong " + r.wrongSize + " of " + r.files + " first " + r.first,
                "The game's files are not all here.\n\n"
                + (r.missing == r.files ? "None of the " + r.files + " files was found."
                   : r.missing + " of " + r.files + " are missing" + (r.wrongSize > 0 ? ", " + r.wrongSize + " have the wrong size (a copy that stopped half-way?)" : "")
                     + ". The first: " + r.first)
                + "\n\nThis app does not bring the game's data. The script duo.ps1 on the PC copies it from your own disc's files to:\n"
                + Setup.home(this));
            return;
        }
        Setup.write(new File(Setup.home(this), "status.txt"), "ready " + r.files + "\n");
        if (checkOnly) return;
        final String test = Setup.testName(getIntent().getStringExtra("test"));
        runOnUiThread(() -> {
            if (isFinishing() || isDestroyed()) return;
            startActivity(new Intent(this, GameActivity.class).putExtras(getIntent()).putExtra("test", test).putExtra("dark", dark));
            overridePendingTransition(0, 0);
            finish();
        });
    }
}
