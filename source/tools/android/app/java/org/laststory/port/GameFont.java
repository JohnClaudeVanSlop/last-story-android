package org.laststory.port;

import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Typeface;
import android.util.Log;
import java.io.File;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;

/**
 * The game's own font, that of its logo and title screen, read while the app runs out of the player's own files
 * (game/files/pack/filesystem.pk): a grey picture and a table of widths; the letters are followed at their edge and
 * drawn as outlines, so they are sharp in any size. Nothing of it is in the app. Without the files, or for a letter
 * it does not have, Android's serif font takes the place. Written plainly, or as the logo is: in capitals, the first
 * letters larger (CAPS: where the words have capitals or numbers; LOGO: every word's first).
 */
final class GameFont {
    static final int PLAINLY = 0, CAPS = 1, LOGO = 2;
    private static final int TABLE = 0xCAB23A95, PICTURE = 0x771C79FB;          // the names' numbers in the archive
    private static final GameFont PLAIN = new GameFont();
    private static volatile GameFont game;
    private static boolean tried;

    static GameFont now() { GameFont f = game; return f == null ? PLAIN : f; }

    /** Once; takes about a tenth of a second, so the start does it beforehand on a thread of its own. */
    static synchronized void load(File home) {
        if (tried || home == null) return;
        File pack = new File(home, "game/files/pack/filesystem.pk"), index = new File(home, "game/files/pack/filesystem.pkh");
        if (!pack.exists() || !index.exists()) return;                          // not copied yet: looked for again
        tried = true;
        try (RandomAccessFile in = new RandomAccessFile(pack, "r")) {
            ByteBuffer names = ByteBuffer.wrap(Files.readAllBytes(index.toPath()));
            game = new GameFont(entry(in, names, TABLE), entry(in, names, PICTURE));
        } catch (Exception | OutOfMemoryError e) { Log.w("laststory", "the game's fonts: " + e); }
    }

    // ---- the archive: a count, then for each file the name's number, place, size, size as packed (0: not packed)
    static byte[] entry(RandomAccessFile in, ByteBuffer names, int name) throws java.io.IOException {
        for (int i = 0, n = names.getInt(0); i < n; ++i) {
            int at = 4 + 16 * i;
            if (names.getInt(at) != name) continue;
            int size = names.getInt(at + 8), packed = names.getInt(at + 12);
            if (size <= 0 || size > 1 << 20 || packed < 0 || packed > 1 << 20) break;
            byte[] b = new byte[packed == 0 ? size : packed];
            in.seek(names.getInt(at + 4) & 0xFFFFFFFFL);
            in.readFully(b);
            return packed == 0 ? b : unpack(b, size);
        }
        throw new java.io.IOException("not there: " + Integer.toHexString(name));
    }
    /** Nintendo's LZ, kinds 10 and 11. */
    private static byte[] unpack(byte[] b, int size) {
        boolean wide = b[0] == 0x11;
        byte[] o = new byte[size];
        int i = 4, n = 0;
        while (n < size) {
            int flags = b[i++];
            for (int bit = 7; bit >= 0 && n < size; --bit) {
                if ((flags >> bit & 1) == 0) { o[n++] = b[i++]; continue; }
                int c = b[i++] & 255, kind = c >> 4, len;
                if (!wide) len = kind + 3;
                else if (kind == 0) { int d = b[i++] & 255; len = ((c & 15) << 4 | d >> 4) + 0x11; c = d; }
                else if (kind == 1) { int d = b[i++] & 255, e = b[i++] & 255; len = ((c & 15) << 12 | d << 4 | e >> 4) + 0x111; c = e; }
                else len = kind + 1;
                int back = ((c & 15) << 8 | b[i++] & 255) + 1;
                for (; len > 0 && n < size; --len, ++n) o[n] = o[n - back];
            }
        }
        return o;
    }

    // ---- one font
    private static final class Glyph { final Path path = new Path(); float wide; }
    private final Map<Character, Glyph> glyphs = new HashMap<>();
    private final Map<Character, float[]> table = new HashMap<>();              // x, y, width, room left, room right, in the picture's points
    private byte[] grey;
    private int w, h, row;
    private float base, unit;                                                   // the line letters stand on, from a row's top; one point in text sizes

    private GameFont() { }
    private GameFont(byte[] widths, byte[] picture) {
        ByteBuffer p = ByteBuffer.wrap(picture), t = ByteBuffer.wrap(widths);
        if (p.getInt(0) != 0x63686e6b || p.getInt(32) != 0) throw new IllegalArgumentException("no grey picture");
        w = p.getInt(36); h = p.getInt(40);
        if (w < 64 || h < 64 || w > 2048 || h > 2048 || picture.length < 64 + w * h / 2) throw new IllegalArgumentException("size " + w + " " + h);
        grey = new byte[w * h];
        int at = 64;                                                            // I4: tiles of 8 x 8, two points in a byte
        for (int ty = 0; ty < h; ty += 8) for (int tx = 0; tx < w; tx += 8) for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; x += 2) {
            int b = picture[at++] & 255;
            grey[(ty + y) * w + tx + x] = (byte) ((b >> 4) * 17); grey[(ty + y) * w + tx + x + 1] = (byte) ((b & 15) * 17);
        }
        int n = t.getShort(0) & 0xFFFF;
        java.util.TreeSet<Integer> tops = new java.util.TreeSet<>();
        for (int i = 0; i < n; ++i) {
            int e = 10 + 14 * i;                                                // letter, x, y, width, room left, (width), room right: the picture is 1024 x 32 wide
            float px = w / 32768f, py = h / 32768f;
            float[] g = {(t.getShort(e + 2) & 0xFFFF) * px, (t.getShort(e + 4) & 0xFFFF) * py, (t.getShort(e + 6) & 0xFFFF) * px, t.getShort(e + 8) * px / 6.4f, t.getShort(e + 12) * px / 6.4f};
            table.put((char) t.getShort(e), g);
            tops.add(Math.round(g[1]));
        }
        row = h;
        for (int a : tops) { Integer b = tops.higher(a); if (b != null && b - a > 4) row = Math.min(row, b - a); }
        float[] cap = table.get('H');
        int top = -1, low = -1;
        for (int y = 0; y < row; ++y) for (int x = 0; x < cap[2]; ++x) if (at((int) cap[0] + x, Math.round(cap[1]) + y) > 127) { if (top < 0) top = y; low = y; }
        if (top < 0) throw new IllegalArgumentException("no letters");
        base = low + 1; unit = 0.68f / (low + 1 - top);
    }
    private int at(int x, int y) { return x < 0 || y < 0 || x >= w || y >= h ? 0 : grey[y * w + x] & 255; }

    private Glyph glyph(char c) {
        Glyph g = glyphs.get(c);
        if (g != null) return g;
        g = new Glyph();
        float[] t = table.get(c);
        if (t != null) {
            g.wide = Math.max(0, t[2] + t[3] + t[4]) * unit;
            follow(g.path, (int) t[0], Math.round(t[1]), Math.round(t[2]) + 1, t[3]);      // exactly its own columns
        } else {
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setTypeface(Typeface.SERIF); p.setTextSize(100);
            String s = String.valueOf(c);
            Path at100 = new Path();
            p.getTextPath(s, 0, 1, 0, 0, at100);
            Matrix m = new Matrix(); m.setScale(0.0106f, 0.0098f);              // a little wider, as the game's
            g.path.addPath(at100, m);
            g.wide = p.measureText(s) * 0.0106f;
        }
        glyphs.put(c, g);
        return g;
    }

    /** Takes away what reaches in from the letters below it in the picture (their accents): small pieces at the lower edge. */
    private static void alone(int[][] v, int n, int m) {
        boolean[][] seen = new boolean[m][n];
        List<List<int[]>> pieces = new ArrayList<>();
        int most = 0;
        for (int y = 1; y < m - 1; ++y) for (int x = 1; x < n - 1; ++x) {
            if (seen[y][x] || v[y][x] < 60) continue;
            List<int[]> p = new ArrayList<>();
            p.add(new int[] {x, y}); seen[y][x] = true;
            for (int i = 0; i < p.size(); ++i) for (int k = 0; k < 9; ++k) {
                int a = p.get(i)[0] + k % 3 - 1, b = p.get(i)[1] + k / 3 - 1;
                if (a > 0 && b > 0 && a < n - 1 && b < m - 1 && !seen[b][a] && v[b][a] >= 60) { seen[b][a] = true; p.add(new int[] {a, b}); }
            }
            pieces.add(p); most = Math.max(most, p.size());
        }
        for (List<int[]> p : pieces) {
            boolean edge = false, first = true, last = true;                    // only in the outermost column: from the letter beside it
            for (int[] q : p) { edge |= q[1] == m - 2; first &= q[0] == 1; last &= q[0] == n - 2; }
            if ((edge || first || last) && p.size() * 3 < most) for (int[] q : p) v[q[1]][q[0]] = 0;
        }
    }

    /** The letter's edge: where the grey crosses the middle, square by square, the inside always on the left hand. */
    private void follow(Path out, int x0, int y0, int wide, float left) {
        final int n = wide + 2, m = row + 2;
        int[][] v = new int[m + 1][n + 1];
        for (int y = 0; y < row; ++y) for (int x = 0; x < wide; ++x) v[y + 1][x + 1] = at(x0 + x, y0 + y);
        alone(v, n, m);
        Map<Integer, Integer> next = new HashMap<>();
        for (int y = 0; y < m; ++y) for (int x = 0; x < n; ++x) {
            int a = v[y][x], b = v[y][x + 1], c = v[y + 1][x + 1], d = v[y + 1][x];
            int T = 2 * (y * (n + 1) + x), L = T + 1, R = L + 2, B = T + 2 * (n + 1);
            boolean joined = a + b + c + d > 4 * 127;
            switch ((a > 127 ? 8 : 0) | (b > 127 ? 4 : 0) | (c > 127 ? 2 : 0) | (d > 127 ? 1 : 0)) {
                case 8: next.put(L, T); break;   case 4: next.put(T, R); break;   case 2: next.put(R, B); break;   case 1: next.put(B, L); break;
                case 12: next.put(L, R); break;  case 6: next.put(T, B); break;   case 3: next.put(R, L); break;   case 9: next.put(B, T); break;
                case 14: next.put(L, B); break;  case 13: next.put(B, R); break;  case 11: next.put(R, T); break;  case 7: next.put(T, L); break;
                case 10: if (joined) { next.put(R, T); next.put(L, B); } else { next.put(L, T); next.put(R, B); } break;
                case 5: if (joined) { next.put(T, L); next.put(B, R); } else { next.put(T, R); next.put(B, L); } break;
                default:
            }
        }
        HashSet<Integer> done = new HashSet<>();
        for (int start : new ArrayList<>(next.keySet())) {
            List<float[]> p = new ArrayList<>();
            for (Integer e = start; e != null && done.add(e); e = next.get(e)) {
                int y = e / 2 / (n + 1), x = e / 2 % (n + 1);
                float one = v[y][x], two = (e & 1) == 0 ? v[y][x + 1] : v[y + 1][x], f = (127.5f - one) / (two - one);
                p.add(new float[] {((e & 1) == 0 ? x + f : x) - 0.5f, ((e & 1) == 0 ? y : y + f) - 0.5f});
            }
            if (p.size() < 4) continue;
            // through the middle of each two points, the points themselves pulling: no corners from the squares
            for (int i = 0; i < p.size(); ++i) {
                float[] q = p.get(i), r = p.get((i + 1) % p.size()), o = p.get((i + p.size() - 1) % p.size());
                if (i == 0) out.moveTo(X((o[0] + q[0]) / 2, left), Y((o[1] + q[1]) / 2));
                out.quadTo(X(q[0], left), Y(q[1]), X((q[0] + r[0]) / 2, left), Y((q[1] + r[1]) / 2));
            }
            out.close();
        }
        out.setFillType(Path.FillType.EVEN_ODD);
    }
    private float X(float x, float left) { return (x + left) * unit; }
    private float Y(float y) { return (y - base) * unit; }

    // ---- words
    private static final float SMALL = 0.8f;
    private static boolean small(String s, int i, int way) {
        if (way == PLAINLY || !Character.isLetter(s.charAt(i))) return false;
        return way == LOGO ? i > 0 && Character.isLetterOrDigit(s.charAt(i - 1)) : Character.isLowerCase(s.charAt(i));
    }
    private static char as(char c, int way) { return way == PLAINLY || c == 'ß' ? c : Character.toUpperCase(c); }
    synchronized float width(String s, float size, int way) {
        float x = 0;
        for (int i = 0; i < s.length(); ++i) x += glyph(as(s.charAt(i), way)).wide * (small(s, i, way) ? SMALL : 1);
        return x * size;
    }
    /** The line as one outline, standing on y = 0. */
    synchronized Path line(String s, float size, int way) {
        Path all = new Path();
        Matrix m = new Matrix();
        float x = 0;
        for (int i = 0; i < s.length(); ++i) {
            Glyph g = glyph(as(s.charAt(i), way));
            float k = small(s, i, way) ? SMALL : 1;
            m.setScale(k * size, k * size); m.postTranslate(x * size, 0);
            all.addPath(g.path, m);
            x += g.wide * k;
        }
        all.setFillType(Path.FillType.EVEN_ODD);
        return all;
    }
    /** Broken at the spaces to fit; a word that is too long alone (a folder's name) is cut. */
    List<String> broken(String text, float size, float room, int way) {
        List<String> all = new ArrayList<>();
        for (String part : text.split("\n", -1)) {
            String now = "";
            for (String word : new ArrayList<>(Arrays.asList(part.split(" ")))) {
                String more = now.isEmpty() ? word : now + " " + word;
                if (width(more, size, way) <= room) { now = more; continue; }
                if (!now.isEmpty()) all.add(now);
                while (word.length() > 1 && width(word, size, way) > room) {
                    int n = word.length() - 1;
                    while (n > 1 && width(word.substring(0, n), size, way) > room) --n;
                    all.add(word.substring(0, n)); word = word.substring(n);
                }
                now = word;
            }
            all.add(now);
        }
        return all;
    }
}
