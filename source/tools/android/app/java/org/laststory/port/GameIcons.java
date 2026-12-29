package org.laststory.port;

import android.graphics.Bitmap;
import android.util.Log;
import java.io.File;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.file.Files;

/**
 * Two of the game's own icon pictures for the controller on the touch screen, read while the app runs out of the player's own files, as
 * GameFont reads the letters; nothing of them is in the app. White, as light as they are bright there. Without the files: none, and
 * TouchPad draws its own.
 */
final class GameIcons {
    // the names' numbers in the archive: data/texture/ icon_action_chara, icon_mark2
    private static final int ACTIONS = 0x0BF99C49, RING = 0x734658F2;
    static final int FIELD = 64;                            // the action pictures: 4 in a row
    private static volatile GameIcons game;
    private static boolean tried;
    final Bitmap actions, ring;

    private GameIcons(Bitmap actions, Bitmap ring) { this.actions = actions; this.ring = ring; }
    static GameIcons now() { return game; }

    static synchronized void load(File home) {
        if (tried || home == null) return;
        File pack = new File(home, "game/files/pack/filesystem.pk"), index = new File(home, "game/files/pack/filesystem.pkh");
        if (!pack.exists() || !index.exists()) return;
        tried = true;
        try (RandomAccessFile in = new RandomAccessFile(pack, "r")) {
            ByteBuffer names = ByteBuffer.wrap(Files.readAllBytes(index.toPath()));
            game = new GameIcons(picture(GameFont.entry(in, names, ACTIONS), 320), picture(GameFont.entry(in, names, RING), 256));
        } catch (Exception | OutOfMemoryError e) { Log.w("laststory", "the game's icons: " + e); }
    }

    /** The console's packed form (blocks of 4 x 4 with two colours each, four blocks to a field of 8 x 8); the upper `high` lines. */
    private static Bitmap picture(byte[] file, int high) throws java.io.IOException {
        ByteBuffer b = ByteBuffer.wrap(file);
        int form = b.getInt(32), w = b.getInt(36), h = Math.min(b.getInt(40), high);
        if (form != 14 || w <= 0 || w > 1024 || h <= 0 || file.length < 64 + w * h / 2) throw new java.io.IOException("not as expected");
        int[] out = new int[w * h], c = new int[4];
        int at = 64;
        for (int ty = 0; ty < h; ty += 8) for (int tx = 0; tx < w; tx += 8) for (int k = 0; k < 4; ++k, at += 8) {
            int one = b.getShort(at) & 0xFFFF, two = b.getShort(at + 2) & 0xFFFF, bits = b.getInt(at + 4);
            c[0] = bright(one); c[1] = bright(two);
            c[2] = one > two ? (2 * c[0] + c[1]) / 3 : (c[0] + c[1]) / 2;
            c[3] = one > two ? (c[0] + 2 * c[1]) / 3 : 0;
            for (int i = 0; i < 16; ++i) out[(ty + (k >> 1) * 4 + (i >> 2)) * w + tx + (k & 1) * 4 + (i & 3)] = c[bits >>> 30 - 2 * i & 3] << 24 | 0xFFFFFF;
        }
        return Bitmap.createBitmap(out, w, h, Bitmap.Config.ARGB_8888);
    }
    private static int bright(int v) { return ((v >> 11) * 255 / 31 * 3 + (v >> 5 & 63) * 255 / 63 * 6 + (v & 31) * 255 / 31) / 10; }
}
