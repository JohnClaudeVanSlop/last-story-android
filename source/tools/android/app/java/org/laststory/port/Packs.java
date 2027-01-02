package org.laststory.port;

import android.content.Context;
import android.net.Uri;
import android.provider.DocumentsContract;
import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

/**
 * What the player adds from their own downloads: the Japanese voices (the undub patch) and a pack of HD textures. None comes with this app.
 * They choose a folder; what is in it is seen by phone/packs.py, out of the files as they were downloaded (.7z, also in parts). The menu only
 * notes the folder and what was found; at the next start the start page has it made: undub/ and hdtex/, beside game/ or on the device.
 * The game's own files stay as they are. files.txt is written last in each: without it the folder counts as not there.
 * In use or not: the settings voices and hd-textures, from the next start on.
 */
final class Packs {
    static final int FOLDER = 9;                               // the folder page's number
    static final String VOICES = "undub", TEXTURES = "hdtex";
    static final String[] KINDS = {VOICES, TEXTURES};
    private static final String FROM = "packs-folder.txt", TODO = "packs-todo.txt", GOES = "packs-delete.txt";
    private static final long VOICES_ROOM = 2950000000L, BESIDE = 500000000L;

    static String setting(String kind) { return kind.equals(VOICES) ? "voices" : "hd-textures"; }
    static String on(String kind) { return kind.equals(VOICES) ? "japanese" : "yes"; }
    static String off(String kind) { return kind.equals(VOICES) ? "english" : "no"; }
    static String name(String kind) { return kind.equals(VOICES) ? "Japanese Voices" : "HD Textures"; }

    // ---- what is here, what is to be made, what is to go
    private static List<File> places(Context c) {
        List<File> l = new ArrayList<>();
        if (!Card.out(c)) l.add(Card.place(c));
        for (File f : new File[] {Setup.home(c), Card.folder(c)}) if (f != null && !l.contains(f)) l.add(f);
        return l;
    }
    /** The whole pack, or null. */
    static File folder(Context c, String kind) {
        for (File p : places(c)) if (new File(p, kind + "/files.txt").length() > 0) return new File(p, kind);
        return null;
    }
    private static List<String> list(Context c, String name) {
        File f = new File(Setup.home(c), name);
        if (f.exists()) try { return Setup.lines(new java.io.FileInputStream(f)); } catch (IOException e) { android.util.Log.w("laststory", "packs: " + e); }
        return new ArrayList<>();
    }
    private static void list(Context c, String name, String kind, boolean in) {
        List<String> l = list(c, name);
        l.removeIf(s -> s.isEmpty() || s.equals(kind));
        if (in) l.add(kind);
        if (l.isEmpty()) new File(Setup.home(c), name).delete(); else Setup.write(new File(Setup.home(c), name), String.join("\n", l) + "\n");
    }
    static boolean going(Context c, String kind) { return list(c, GOES).contains(kind); }
    /** Ready to be used. */
    static boolean there(Context c, String kind) { return folder(c, kind) != null && !going(c, kind); }
    static boolean waits(Context c, String kind) { return list(c, TODO).contains(kind) && !there(c, kind); }
    /** The next one to be made at this start, or null. */
    static String next(Context c) {
        for (String k : KINDS) if (list(c, TODO).contains(k)) { if (folder(c, k) == null) return k; list(c, TODO, k, false); }
        return null;
    }

    /** Deleted at the next start: the running game may be reading them. */
    static void drop(Context c, Settings s, String kind) { s.set(setting(kind), off(kind)); list(c, TODO, kind, false); list(c, GOES, kind, true); }
    static boolean anyGoing(Context c) { return !list(c, GOES).isEmpty(); }
    static void clear(Context c) throws IOException {
        for (String k : KINDS) if (going(c, k)) { wipe(c, k); list(c, GOES, k, false); }
    }
    private static void wipe(Context c, String kind) throws IOException {
        for (File p : places(c)) { File f = new File(p, kind); new File(f, "files.txt").delete(); Maker.clear(f); }
    }

    // ---- the player's folder
    /** Its .7z files, and those one folder further in; read for the program, which has no right of its own to them. */
    static final class Source implements AutoCloseable {
        final List<String> names = new ArrayList<>();
        final List<Long> sizes = new ArrayList<>();
        private final List<Uri> files = new ArrayList<>();
        private final Context c;
        private final Uri tree;
        private android.os.ParcelFileDescriptor open;
        private java.nio.channels.FileChannel in;
        private int which = -1;

        Source(Context c, Uri tree) throws IOException {
            this.c = c; this.tree = tree;
            try { add(DocumentsContract.getTreeDocumentId(tree), "", true); }
            catch (RuntimeException e) { throw new IOException("The folder could not be read.", e); }
        }
        private void add(String folder, String before, boolean further) {
            final String[] what = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE};
            List<String[]> folders = new ArrayList<>();
            try (android.database.Cursor q = c.getContentResolver().query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, folder), what, null, null, null)) {
                while (q != null && q.moveToNext()) {
                    String id = q.getString(0), name = ("" + q.getString(1)).replaceAll("[\\t\\n\\r/]", " ");
                    if (DocumentsContract.Document.MIME_TYPE_DIR.equals(q.getString(2))) { if (further) folders.add(new String[] {id, name}); continue; }
                    if (!name.toLowerCase(java.util.Locale.ROOT).matches(".*\\.7z(\\.\\d{3})?")) continue;
                    files.add(DocumentsContract.buildDocumentUriUsingTree(tree, id)); names.add(before + name); sizes.add(q.getLong(3));
                }
            }
            for (String[] f : folders) add(f[0], before + f[1] + "/", false);
        }
        /** "want NUMBER FROM LENGTH" */
        void give(String line, OutputStream to) throws IOException {
            String[] w = line.split(" ");
            final int k = Integer.parseInt(w[1]), n = Integer.parseInt(w[3]);
            final long from = Long.parseLong(w[2]);
            if (n < 0 || n > 4 << 20) throw new IOException("asked for too much");
            if (k != which) {
                close();
                try { open = c.getContentResolver().openFileDescriptor(files.get(k), "r"); } catch (java.io.FileNotFoundException | SecurityException e) { open = null; }
                if (open == null) throw new IOException("The chosen files are not there any more.");
                in = new java.io.FileInputStream(open.getFileDescriptor()).getChannel(); which = k;
            }
            ByteBuffer b = ByteBuffer.allocate(n);
            while (b.hasRemaining() && in.read(b, from + b.position()) > 0) { /* on */ }
            if (b.hasRemaining()) throw new IOException("This file could not be read: " + names.get(k));
            to.write(b.array());
            to.flush();
        }
        @Override public void close() throws IOException { which = -1; if (in != null) in.close(); if (open != null) open.close(); in = null; open = null; }
    }

    /** The folder was chosen: what is in it? Returns what to tell the player, in their language. Takes some seconds. */
    static String choose(Context c, Settings s, Uri tree) {
        final List<String> odd = new ArrayList<>();
        final long[] size = {-1, -1};                          // of the voices, of the textures
        try (Source from = new Source(c, tree)) {
            new Maker(c, line -> {
                String[] w = line.split(" ");
                if (line.equals("found undub")) size[0] = VOICES_ROOM;
                else if (line.startsWith("found hdtex ") && w.length == 4) size[1] = Long.parseLong(w[3]) + BESIDE;
                else if (line.startsWith("odd ")) odd.add(line.substring(4));
            }).packs(from, "look");
        } catch (Exception e) {
            android.util.Log.e("laststory", "packs", e);
            return Words.of("The folder could not be read.") + "\n\n(" + e.getMessage() + ")";
        }
        final String why = odd.isEmpty() ? "" : "\n\n(" + String.join("; ", odd) + ")";
        if (size[0] < 0 && size[1] < 0) return Words.of("Neither the undub patch nor a pack of HD textures was found in this folder.") + why;
        StringBuilder found = new StringBuilder();
        boolean make = false;
        for (int i = 0; i < KINDS.length; ++i) {
            final String k = KINDS[i];
            if (size[i] < 0) continue;
            found.append(found.length() > 0 ? ", " : "").append(Words.of(name(k)));
            s.set(setting(k), on(k));
            if (there(c, k)) continue;
            make = true;
            list(c, TODO, k, true);
        }
        if (!make) return Words.of("Found: %1. They are here already, and on from the next start.", found) + why;
        try { c.getContentResolver().takePersistableUriPermission(tree, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION); } catch (SecurityException e) { android.util.Log.w("laststory", "packs: not kept: " + e); }
        Setup.write(new File(Setup.home(c), FROM), tree + "\n");
        return Words.of("Found: %1.\n\nThey are put in at the next start of the game. That can take ten minutes or more; keep the folder until then.", found) + why;
    }

    /** Where there is room; where a part of it lies already, if it was broken off. */
    private static File target(Context c, String kind, long need) {
        List<File> all = places(c);
        for (File p : all) if (new File(p, kind + "/from.txt").exists()) return p;
        for (File p : all) if (Card.free(p) >= need) return p;
        return all.get(0);                                     // (packs.py says how much is missing)
    }
    /** Makes one of them; told: the lines of packs.py. What is thrown is for the player's eyes. */
    static void make(Context c, Settings s, String kind, Maker.Said told) throws Exception {
        try (Source from = new Source(c, Uri.parse(list(c, FROM).get(0)))) {
            final long[] need = {VOICES_ROOM};
            if (kind.equals(TEXTURES)) new Maker(c, l -> { String[] w = l.split(" "); if (l.startsWith("found hdtex ") && w.length == 4) need[0] = Long.parseLong(w[3]) + BESIDE; }).packs(from, "look");
            File out = new File(target(c, kind, need[0]), kind);
            if (kind.equals(VOICES)) new Maker(c, told).packs(from, kind, new File(Card.place(c), "game").getPath(), out.getPath());
            else new Maker(c, told).packs(from, kind, out.getPath());
            list(c, TODO, kind, false);
        } catch (Exception e) {
            android.util.Log.e("laststory", "packs", e);
            s.set(setting(kind), off(kind));                   // the game is to start; the folder can be chosen again
            list(c, TODO, kind, false);
            wipe(c, kind);
            String m = "" + e.getMessage();
            int k = m.indexOf("wrong: ");
            throw new IOException(k >= 0 ? m.substring(k + 7).trim() : e instanceof IndexOutOfBoundsException ? "The chosen folder is not known any more." : m);
        }
    }

    /** Before the game's program starts. The voices are named to it also when they are not used: a quick save made with them needs them. Returns what to tell the player, or "". */
    static String prepare(Context c, Settings s) {
        File v = folder(c, VOICES), t = folder(c, TEXTURES);
        final boolean voices = s.get("voices").equals("japanese"), textures = s.yes("hd-textures");
        Settings.env("WIIKIT_OVER", v == null ? "" : v.getPath());
        Settings.env("WIIKIT_OVER_USE", voices ? "1" : "0");
        Settings.env("WIIKIT_HDTEX", t != null && textures ? t.getPath() : "");
        if (t != null && textures) {                           // how much of them may lie in the memory at once
            android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
            c.getSystemService(android.app.ActivityManager.class).getMemoryInfo(m);
            Settings.env("WIIKIT_HDMB", m.totalMem > 10500000000L ? "2048" : m.totalMem > 7000000000L ? "1024" : "512");
        }
        return voices && v == null ? "The Japanese voices are not there. The English ones are used." : textures && t == null ? "The HD textures are not there. The game's own are used." : "";
    }

    private Packs() {}
}
