package org.laststory.port;

import android.graphics.Bitmap;
import android.os.BatteryManager;
import android.os.Build;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.time.LocalDateTime;
import java.time.format.DateTimeFormatter;

/**
 * A report: reports/NNN-date-time/ in the app's folder, for Claude to fetch (port/tools/android/reports.ps1). In it
 * the last ten seconds' pictures (0- the one on the screen, 1- six a second, 2- the last second, each one; "between":
 * an in-between picture), log.txt, settings.txt, report.txt (version, place, state) and a copy of the game's saves.
 */
final class Report {
    static final long ROOM = 300L << 20;        // so much must be free

    static File folder(GameActivity a) { return new File(Setup.runDir(a, a.test()), "reports"); }

    /** Everything but the pictures; null if there is no room or it cannot be written. */
    static File begin(GameActivity a, File reports, String kind) {
        try {
            reports.mkdirs();
            if (reports.getUsableSpace() < ROOM) { a.sign("Not saved: less than 300 MB free on the device."); return null; }
            int n = 0;
            String[] there = reports.list();
            if (there != null) for (String s : there) if (s.matches("\\d{3,}-.*")) n = Math.max(n, Integer.parseInt(s.substring(0, s.indexOf('-'))));
            LocalDateTime now = LocalDateTime.now();
            File dir = new File(reports, String.format(java.util.Locale.ROOT, "%03d-%s", n + 1, now.format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss"))));
            if (!dir.mkdir()) { a.sign("Not saved: the folder could not be made."); return null; }
            BatteryManager b = a.getSystemService(BatteryManager.class);
            StringBuilder s = new StringBuilder();
            s.append(kind).append(' ').append(n + 1).append(", ").append(now.withNano(0)).append('\n');
            s.append("version: ").append(a.version()).append('\n');
            s.append("place: ").append(GameActivity.place()).append("   (kind, number, area, chapter)\n");
            s.append("now: ").append(GameActivity.stats()).append("   (game frames a second, pictures a second, delay in ms, resolution, cutscene)\n");
            s.append("device: ").append(Build.MODEL).append(", Android ").append(Build.VERSION.RELEASE).append(", ").append(Build.FINGERPRINT).append('\n');
            if (b != null) s.append("battery: ").append(b.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)).append("%, charging: ").append(b.isCharging()).append('\n');
            s.append("test: ").append(a.test().isEmpty() ? "no" : a.test()).append('\n');
            Setup.write(new File(dir, "report.txt"), s.toString());
            File run = Setup.runDir(a, a.test());
            copy(new File(run, "log.txt"), new File(dir, "log.txt"), 4 << 20);
            copy(a.settings().file(), new File(dir, "settings.txt"), 1 << 20);
            tree(new File(run, "nand"), new File(dir, "nand"));
            return dir;
        } catch (Exception e) {
            Log.e("laststory", "report", e);
            a.sign("Not saved: %1", e.getMessage());
            return null;
        }
    }

    /** At most so many bytes, from the end. */
    static void copy(File from, File to, long most) throws java.io.IOException {
        if (!from.exists()) return;
        try (RandomAccessFile in = new RandomAccessFile(from, "r"); FileOutputStream out = new FileOutputStream(to)) {
            in.seek(Math.max(0, in.length() - most));
            byte[] b = new byte[1 << 16];
            for (int n; (n = in.read(b)) > 0;) out.write(b, 0, n);
        }
    }
    static void tree(File from, File to) throws java.io.IOException {
        File[] all = from.listFiles();
        if (all == null) return;
        to.mkdirs();
        for (File f : all) if (f.getName().equals("spare.bin")) continue; else if (f.isDirectory())   // (room kept for saves, nothing in it)
            tree(f, new File(to, f.getName())); else copy(f, new File(to, f.getName()), 64L << 20);
    }

    /** One picture, from the game's program, on its writing thread. */
    static boolean picture(String path, int w, int h, ByteBuffer rgba) {
        Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        try (FileOutputStream out = new FileOutputStream(path + ".jpg")) {
            b.copyPixelsFromBuffer(rgba);
            return b.compress(Bitmap.CompressFormat.JPEG, 90, out);
        } catch (Exception e) {
            Log.w("laststory", "report: " + e);
            return false;
        } finally { b.recycle(); }
    }
    private Report() {}
}
