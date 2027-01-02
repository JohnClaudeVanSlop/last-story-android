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
    private GameText text, again, speed, place, driver, packs, licences;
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
        box.setPadding(2 * pad, pad, 2 * pad, pad / 3);
        LinearLayout low = new LinearLayout(this), row = new LinearLayout(this);              // the buttons: always to be seen, however long the text is
        low.setOrientation(LinearLayout.VERTICAL);
        low.setGravity(Gravity.CENTER_HORIZONTAL);
        low.setPadding(pad, pad / 3, pad, pad / 2);
        float dp = getResources().getDisplayMetrics().density;
        Look.Title title = new Look.Title(this);
        title.setText("The Last Story");
        box.addView(title, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        text = new GameText(this, 16, Look.TEXT, GameFont.PLAINLY);
        text.setPadding(0, pad / 2, 0, 0);
        again = new GameText(this, 19, Look.TEXT, GameFont.CAPS).lit(true);
        again.setText("Check again");
        again.setBackground(Look.bar(dp));
        again.setPadding(pad, pad / 3, pad, pad / 3);
        again.setFocusable(true);                                   // (A or Enter presses it, as a tap does)
        again.setFocusedByDefault(true);                            // (a controller's first press lights this one)
        again.setVisibility(View.INVISIBLE);
        again.setOnClickListener(v -> look());
        box.addView(text);
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        low.addView(again, p);
        low.addView(row, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        speed = new GameText(this, 17, Look.TEXT, GameFont.CAPS);           // how the game is built: the player's choice, also while it builds
        speed.setPadding(pad / 2, pad / 3, pad / 2, pad / 3);
        speed.setFocusable(true);
        speed.setVisibility(View.GONE);
        speed.setOnClickListener(v -> { Maker.gentle = !Maker.gentle; new Settings(new File(Setup.home(this), "settings.txt")).set("gentle-build", Maker.gentle ? "yes" : "no"); speed(); });
        row.addView(speed);
        place = new GameText(this, 17, Look.TEXT, GameFont.CAPS);           // where the game's files go: the device or the SD card
        place.setPadding(pad / 2, pad / 3, pad / 2, pad / 3);
        place.setFocusable(true);
        place.setVisibility(View.GONE);
        row.addView(place);
        driver = new GameText(this, 17, Look.TEXT, GameFont.CAPS);          // only after a start without a picture
        driver.setText("Choose a graphics driver");
        driver.setPadding(pad / 2, pad / 3, pad / 2, pad / 3);
        driver.setFocusable(true);
        driver.setVisibility(View.GONE);
        driver.setOnClickListener(v -> {
            try { startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), Driver.FILE); }
            catch (android.content.ActivityNotFoundException e) { text.setText("This device has no page to choose a file with."); }
        });
        row.addView(driver);
        packs = new GameText(this, 17, Look.TEXT, GameFont.CAPS);           // the Japanese voices and HD textures, out of a folder of the player's
        packs.setPadding(pad / 2, pad / 3, pad / 2, pad / 3);
        packs.setFocusable(true);
        packs.setVisibility(View.GONE);
        packs.setOnClickListener(v -> {
            try { startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), Packs.FOLDER); }
            catch (android.content.ActivityNotFoundException e) { text.setText("This device has no page to choose a folder with."); }
        });
        row.addView(packs);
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
        all.addView(box);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setBackgroundColor(Color.BLACK);
        page.addView(all, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
        page.addView(low, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        if (dark && !getIntent().getBooleanExtra("menus", false)) { box.setVisibility(View.INVISIBLE); low.setVisibility(View.INVISIBLE); }
        setContentView(page);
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
    private void speed() { speed.setText(Maker.gentle ? "Build speed: gentle (cooler, slower)" : "Build speed: fast (gets warm)"); speed.setVisibility(View.VISIBLE); }
    private void offer(String before, boolean files) {
        if (!making) Maker.gentle = new Settings(new File(Setup.home(this), "settings.txt")).yes("gentle-build");
        final boolean had = new File(Setup.home(this), COPY).exists(), card = Card.on(this), choice = !making && !files && !Card.begun(this) && Card.folder(this) != null;
        final String room = card ? "It needs about 5 GB on the SD card (free now: " + gb(Card.free(Card.place(this))) + ") and 2 GB on the device (free now: " + gb(Card.free(Setup.home(this))) + ")."
            : "It needs 7 GB of free space (free now: " + gb(Card.free(Setup.home(this))) + ")";
        runOnUiThread(() -> {
            text.setText(files ? before + "The game's files are all here. Its program has to be built, once for this version of the app; the disc copy is not needed for it.\n\nThis takes about a quarter of an hour on a fast device. Best on the charger, with this page open. If it is broken off, it goes on where it was.\n\nThe device gets warm while it builds; if it gets too hot, press Build speed for a gentler build, now or while it builds."
                : before + "This app holds none of the game's code, pictures, music or text. It needs a copy of your own disc: the European version (SLSP01), as .rvz file on this device. "
                + "It takes the game out of it and builds its own program from it, here on the device. Nothing is sent anywhere.\n\n"
                + "So far the app was only tested on the Retroid Pocket Duo and the Retroid Pocket 6. Other devices may work or not.\n\n"
                + "This happens once and takes a while, about a quarter of an hour on a fast device. " + room + (card ? "" : ".") + " Best on the charger, with this page open. "
                + "If it is broken off, it goes on where it was.\n\nThe device gets warm while it builds; if it gets too hot, press Build speed for a gentler build, now or while it builds.");
            again.setText(files || had ? "Go on" : "Choose the disc copy");
            again.setOnClickListener(v -> { if (files || had) goOn(); else choose(); });
            again.setVisibility(View.VISIBLE);
            licences.setVisibility(View.VISIBLE);
            speed();
            packsWord();
            packs.setVisibility(making ? View.GONE : View.VISIBLE);
            place.setVisibility(choice ? View.VISIBLE : View.GONE);
            if (choice) {
                place.setText(card ? "Game files go to: SD card" : "Game files go to: device");
                place.setOnClickListener(v -> { put(!card); offer(before, false); place.requestFocus(); });
            }
            again.requestFocus();
        });
    }
    private static String gb(long bytes) { return bytes / 100000000L / 10.0 + " GB"; }
    /** Nothing of the game is here yet: it goes there. */
    private void put(boolean onCard) {
        Card.now(this, onCard ? Card.folder(this) : null);
        new Settings(new File(Setup.home(this), "settings.txt")).set("game-files", Card.on(this) ? "card" : "device");
    }
    /** What is missing for the whole game there; "": nothing. */
    private String room(boolean onCard) {
        long device = Card.free(Setup.home(this)), card = onCard ? Card.free(Card.folder(this)) : 0;
        if (!onCard) return device < 7000000000L ? "the game needs 7 GB, and " + gb(device) + " are free" : "";
        return card < Card.GAME ? "the game needs 5.3 GB on the SD card, and " + gb(card) + " are free" : device < Card.BUILD ? "the game needs 1.7 GB on the device besides the SD card, and " + gb(device) + " are free" : "";
    }

    // ---- the game's files to the SD card or back, as chosen in the menu
    private static boolean moving;
    private void move(boolean toCard) {
        final String what = toCard ? "Moving the game's files to the SD card" : "Moving the game's files to the device";
        runOnUiThread(() -> { getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); again.setVisibility(View.INVISIBLE); if (!moving) text.setText(what + "\n\n0 %"); });
        synchronized (StartActivity.class) { if (moving) return; moving = true; }
        final Context app = getApplicationContext();
        new Thread(() -> {
            String wrong = "";
            final int[] told = {-1};
            try {
                Card.move(app, toCard, (done, of) -> {
                    final int p = (int) (100 * done / Math.max(1, of));
                    synchronized (told) { if (p <= told[0]) return; told[0] = p; }
                    Setup.write(new File(Setup.home(app), "status.txt"), "moving " + p + "\n");
                    StartActivity s = shown;
                    if (s != null) s.runOnUiThread(() -> s.text.setText(what + "\n\n" + p + " %\n\nThis can take ten minutes or more, depending on the card, and happens once. Keep the card in the device and this page open. If it is broken off, it goes on where it was. Your saves are not touched."));
                });
            } catch (Exception e) {
                android.util.Log.e("laststory", "moving", e);
                wrong = "" + e.getMessage();
                new Settings(new File(Setup.home(app), "settings.txt")).set("game-files", Card.on(app) ? "card" : "device");       // as it was: no new try at each start
            }
            moving = false;
            StartActivity s = shown;
            if (s == null) return;
            if (wrong.isEmpty()) s.runOnUiThread(s::fresh);
            else s.say("move-failed " + wrong.replace('\n', ' '), "The game's files could not be moved:\n\n" + wrong + "\n\nThey stay where they were, and the game works as before.");
        }, "move").start();
    }
    // ---- the add-ons out of the folder that was chosen (Packs)
    private static boolean adding;
    private void addOns() {
        runOnUiThread(() -> { getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); again.setVisibility(View.INVISIBLE); if (!adding) text.setText("Getting ready…"); });
        synchronized (StartActivity.class) { if (adding) return; adding = true; }
        final Context app = getApplicationContext();
        new Thread(() -> {
            StringBuilder wrong = new StringBuilder();
            for (String kind; (kind = Packs.next(app)) != null; ) {
                final String what = kind.equals(Packs.VOICES) ? "Putting in the Japanese voices" : "Putting in the HD textures", k = kind;
                final int[] told = {-1};
                try {
                    Packs.make(app, new Settings(new File(Setup.home(app), "settings.txt")), kind, line -> {
                        String[] w = line.split(" ");
                        if (w.length != 3 || !w[0].equals(k) || !w[1].matches("\\d{1,15}") || !w[2].matches("[1-9]\\d{0,14}")) return;
                        final int p = (int) (100 * Long.parseLong(w[1]) / Long.parseLong(w[2]));
                        if (p <= told[0]) return;
                        told[0] = p;
                        Setup.write(new File(Setup.home(app), "status.txt"), k + " " + p + "\n");
                        StartActivity s = shown;
                        if (s != null) s.runOnUiThread(() -> s.text.setText(what + "\n\n" + p + " %\n\nThis can take ten minutes or more and happens once. Keep this page open. Your saves and the game's own files are not touched."));
                    });
                } catch (Exception e) { wrong.append(wrong.length() > 0 ? "\n\n" : "").append(kind.equals(Packs.VOICES) ? "The Japanese voices could not be put in: " : "The HD textures could not be put in: ").append(e.getMessage()); }
            }
            adding = false;
            StartActivity s = shown;
            if (s == null) return;
            if (wrong.length() == 0) s.runOnUiThread(s::fresh);
            else {
                s.say("packs-failed " + wrong.toString().replace('\n', ' '), wrong + "\n\nThe game works as before, without them. You can choose the folder again in the game's menu: Add-Ons.");
                s.runOnUiThread(() -> { s.again.setText("Start the game"); s.again.setOnClickListener(v -> s.fresh()); });
            }
        }, "add-ons").start();
    }
    /** On the page before the building: they can be chosen there already, and are put in after it. */
    private void packsWord() {
        StringBuilder b = new StringBuilder();
        for (String k : Packs.KINDS) if (Packs.waits(this, k) || Packs.there(this, k)) b.append(b.length() > 0 ? ", " : "").append(k.equals(Packs.VOICES) ? "Japanese voices" : "HD textures");
        packs.setText("Add-ons: " + (b.length() > 0 ? b : "none"));
    }
    private void packsTaken(android.net.Uri tree) {
        final String before = text.getText().toString();
        text.setText("Looking through the folder…");
        new Thread(() -> {
            final String said = Packs.choose(this, new Settings(new File(Setup.home(this), "settings.txt")), tree);
            runOnUiThread(() -> { if (isDestroyed()) return; text.setText(making ? far : said + "\n\n" + before); packsWord(); });
        }, "packs").start();
    }
    private void noCard() {
        say("no-card", "The game's files are on an SD card, and that card is not in the device. Put it in, then check again.\n\nYour saves are on the device and are not touched.");
        if (Maker.kit(this)) runOnUiThread(() -> {
            place.setText("Without that card: install the game again");
            place.setOnClickListener(v -> { place.setVisibility(View.GONE); put(false); look(); });
            place.setVisibility(View.VISIBLE);
        });
    }
    // ---- a graphics driver of the player's own, for a device whose own does not do (Driver)
    private static boolean anyway;                        // tried again in spite of the last start
    private void driver(String why) {
        final Settings s = new Settings(new File(Setup.home(this), "settings.txt"));
        final boolean own = s.get("graphics-driver").equals("chosen");
        say("no-start", why + "\n\nYou can try again. If it stays so, restart the device, or try another graphics driver: a .zip file as emulators use them (Turnip, for instance). None comes with this app. "
            + "If the game does not run with it, it goes back to the device's own by itself.\n\nGraphics driver now: " + (own ? Driver.name(this) : "the device's own"));
        runOnUiThread(() -> {
            again.setText("Start the game");
            again.setOnClickListener(v -> { anyway = true; fresh(); });
            driver.setVisibility(View.VISIBLE);
            place.setText("Use the device's own");
            place.setOnClickListener(v -> { s.set("graphics-driver", "device"); driver(why); });
            place.setVisibility(own ? View.VISIBLE : View.GONE);
        });
    }
    private void driverTaken(android.net.Uri file) {
        new Thread(() -> {
            String said;
            try (java.io.InputStream in = getContentResolver().openInputStream(file)) {
                said = "The driver is here: " + Driver.take(this, in);
                new Settings(new File(Setup.home(this), "settings.txt")).set("graphics-driver", "chosen");
            } catch (Driver.Wrong e) { said = e.getMessage(); } catch (java.io.IOException | RuntimeException e) { android.util.Log.w("laststory", "driver: " + e); said = "The file could not be read."; }
            driver(said);
        }, "driver").start();
    }
    private void choose() {
        try { startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), 1); }
        catch (android.content.ActivityNotFoundException e) { text.setText("This device has no page to choose a file with."); }
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == Driver.FILE && result == RESULT_OK && data != null && data.getData() != null) { driverTaken(data.getData()); return; }
        if (request == Packs.FOLDER) { if (result == RESULT_OK && data != null && data.getData() != null) packsTaken(data.getData()); return; }
        if (request != 1 || result != RESULT_OK || data == null || data.getData() == null) return;
        try { getContentResolver().takePersistableUriPermission(data.getData(), Intent.FLAG_GRANT_READ_URI_PERMISSION); } catch (SecurityException e) { android.util.Log.w("laststory", "not kept: " + e); }
        Setup.write(new File(Setup.home(this), COPY), data.getData() + "\n");
        goOn();
    }
    private static boolean whole(Context c) { try { return Setup.check(c).ok(); } catch (java.io.IOException e) { return false; } }
    private void goOn() {
        again.setVisibility(View.INVISIBLE);
        licences.setVisibility(View.GONE);
        place.setVisibility(View.GONE);
        packs.setVisibility(View.GONE);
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
                new Maker(app, line -> { Setup.write(new File(home, "status.txt"), line + "\n"); far = inWords(line); StartActivity s = shown; if (s != null) s.runOnUiThread(() -> s.text.setText(far)); }).all(f, new File(Card.place(app), "game"));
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
    private void fresh() { speed.setVisibility(View.GONE); packs.setVisibility(View.GONE); driver.setVisibility(View.GONE); place.setVisibility(View.GONE); again.setText("Check again"); again.setOnClickListener(v -> look()); look(); }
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
        place.setVisibility(View.GONE);
        text.setText("Looking for the game's files…");
        new Thread(() -> {
            if (Setup.home(this) != null) GameFont.load(Card.place(this));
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
        if (moving) { move(false); return; }                   // (only its page again)
        if (adding) { addOns(); return; }
        if (Card.out(this)) { noCard(); return; }
        Setup.Check r = Setup.check(this);
        if (Maker.kit(this) && !(r.ok() && Maker.current(this))) {
            Setup.write(new File(Setup.home(this), "status.txt"), "no-game\n");
            if (!Card.begun(this)) {
                String room = room(Card.on(this));
                if (!room.isEmpty() && (Card.on(this) || Card.folder(this) != null) && room(!Card.on(this)).isEmpty()) { put(!Card.on(this)); room = ""; }      // there it fits
                if (!room.isEmpty()) {
                    say("no-room", "There is not enough free space: " + room + ". Make some room" + (Card.folder(this) == null ? " or put in an SD card" : "") + ", then check again.");
                    return;
                }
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
        final String test = Setup.testName(getIntent().getStringExtra("test"));
        Card.tidy(this);                                       // (what an earlier move left in the old place)
        final boolean toCard = new Settings(new File(Setup.home(this), "settings.txt")).get("game-files").equals("card");
        if (test.isEmpty() && !checkOnly && toCard != Card.on(this) && (!toCard || Card.folder(this) != null)) { move(toCard); return; }
        if (test.isEmpty() && !checkOnly) {
            if (Packs.anyGoing(this)) { runOnUiThread(() -> text.setText("Making room…")); Packs.clear(this); }
            if (Packs.next(this) != null) { addOns(); return; }
        }
        Setup.write(new File(Setup.home(this), "status.txt"), "ready " + r.files + "\n");
        if (checkOnly) return;
        if (!test.isEmpty() && getPackageName().endsWith(".test") && getIntent().getStringExtra("driver") != null) {          // a script's trial: a .zip beside its settings, as if it was chosen
            final File run = Setup.runDir(this, test);
            String said;
            try (java.io.InputStream in = new java.io.FileInputStream(new File(run, "driver.zip"))) { said = "taken " + Driver.take(this, in); } catch (Driver.Wrong e) { said = "not taken: " + e.getMessage(); }
            Setup.write(new File(run, "driver-said.txt"), said + "\n");
            Settings.of(this, test).set("graphics-driver", said.startsWith("taken ") ? "chosen" : "device");
        }
        final String why = test.isEmpty() && !anyway ? Driver.noStart(this) : "";
        anyway = false;
        if (!why.isEmpty()) { driver(why); return; }
        runOnUiThread(() -> {
            if (isFinishing() || isDestroyed()) return;
            startActivity(new Intent(this, GameActivity.class).putExtras(getIntent()).putExtra("test", test).putExtra("dark", dark));
            overridePendingTransition(0, 0);
            finish();
        });
    }
}
