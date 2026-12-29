package org.laststory.port;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;
import android.view.View;

/**
 * How the port's own pages look: laid out like the game's shop, in the manner of its logo (the user, 29 Dec 2026): an
 * engraved sun with a halo, long flowing lines, a lance that becomes the line under the words, dark capitals in pale
 * gold light. Everything here is drawn for this port; no picture of the game is used.
 */
final class Look {
    static final int TEXT = 0xFFF6F0DC, SOFT = 0xFFCFC5A6, VALUE = 0xFFEBDDB0, GOLD = 0xFFD9B45A, PALE = 0xFFFFF4CF, INK = 0xFF24170C;

    /** A stroke that is thick in the middle and pointed at both ends, along a curve. */
    private static void blade(Path p, float x0, float y0, float cx0, float cy0, float cx1, float cy1, float x1, float y1, float thick) {
        float dx = x1 - x0, dy = y1 - y0, l = (float) Math.max(0.001, Math.hypot(dx, dy)), nx = -dy / l * thick, ny = dx / l * thick;
        p.moveTo(x0, y0);
        p.cubicTo(cx0, cy0, cx1, cy1, x1, y1);
        p.cubicTo(cx1 + nx, cy1 + ny, cx0 + nx, cy0 + ny, x0, y0);
        p.close();
    }

    private abstract static class Drawn extends Drawable {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final float dp;
        Drawn(float dp) { this.dp = dp; }
        @Override public void setAlpha(int a) { }
        @Override public void setColorFilter(ColorFilter f) { }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
        void fill(int color) { paint.setShader(null); paint.setStyle(Paint.Style.FILL); paint.setColor(color); }
        void line(int color, float wide) { paint.setShader(null); paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(wide); paint.setColor(color); }
    }

    /** What is chosen: a bar of pale gold light, its upper and lower line running out in points. */
    static Drawable bar(float dp) {
        return new Drawn(dp) {
            @Override public void draw(Canvas c) {
                Rect b = getBounds();
                float e = 2.5f * dp, in = 5 * dp;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(0xFFFFFFFF);
                paint.setShader(new LinearGradient(0, b.top + e, 0, b.bottom - e, 0xFFF8EDC4, 0xFFD8BC78, Shader.TileMode.CLAMP));
                c.drawRect(b.left + in, b.top + e, b.right - in, b.bottom - e, paint);
                Path p = new Path();
                lance(p, b.left, b.top + e, b.right, 1.1f * dp); lance(p, b.left, b.bottom - e, b.right, 1.1f * dp);
                line(0x70201408, 1.2f * dp); c.drawPath(p, paint);
                fill(0xFFFFF6D6); c.drawPath(p, paint);
            }
        };
    }
    /** A line that is thickest near its left end and runs out in points. */
    private static void lance(Path p, float x0, float y, float x1, float thick) {
        float m = x0 + (x1 - x0) * 0.12f;
        p.moveTo(x0, y); p.lineTo(m, y - thick); p.lineTo(x1, y); p.lineTo(m, y + thick); p.close();
    }
    /** The fine frame, its lines running past the corners; with the small sun on its lower corner it needs VINE below. */
    static final int VINE = 15;
    static Drawable box(float dp, boolean vine) {
        return new Drawn(dp) {
            @Override public void draw(Canvas c) {
                Rect b = getBounds();
                float low = b.bottom - (vine ? VINE * dp : 0) - dp, right = b.right - (vine ? 9 * dp : dp), left = b.left + dp, top = b.top + dp;
                fill(0x9C0E0B07); c.drawRect(left, top, right, low, paint);
                line(0x60000000, 2.8f * dp); c.drawRect(left, top, right, low, paint);
                line(0xD0CDB98A, 1.1f * dp); c.drawRect(left, top, right, low, paint);
                if (!vine) return;
                Path p = new Path();
                float w = right - left;
                blade(p, right - w * 0.6f, low + 12 * dp, right - w * 0.4f, low + 3 * dp, right - w * 0.2f, low + 10 * dp, right - 4 * dp, low + 2 * dp, 1.3f * dp);
                blade(p, right - w * 0.42f, low + 13 * dp, right - w * 0.3f, low + 6 * dp, right - w * 0.15f, low + 12 * dp, right - 4 * dp, low + 3 * dp, 0.9f * dp);
                fill(0xB0CDB98A); c.drawPath(p, paint);
                c.save(); c.translate(right - 2 * dp, low); c.scale(dp, dp); sun(c, paint, 11, 22); c.restore();
            }
        };
    }
    /** The dark band at the foot of the page, with the words about what is chosen. */
    static Drawable foot(float dp) {
        return new Drawn(dp) {
            @Override public void draw(Canvas c) {
                Rect b = getBounds();
                fill(0xD0120E09); c.drawRect(b.left, b.top, b.right, b.bottom, paint);
                Path p = new Path(); lance(p, b.left + 8 * dp, b.top + 1.2f * dp, b.right - 8 * dp, 1.1f * dp);
                fill(0xFFCDB98A); c.drawPath(p, paint);
            }
        };
    }
    /** Darker towards the edges, as the game is behind its shop. */
    static Drawable shade(float dp) {
        return new Drawn(dp) {
            @Override public void draw(Canvas c) {
                Rect b = getBounds();
                paint.setStyle(Paint.Style.FILL); paint.setColor(0xFFFFFFFF);
                paint.setShader(new LinearGradient(b.left, 0, b.left + b.width() * 0.75f, 0, 0xA0080502, 0x00000000, Shader.TileMode.CLAMP));
                c.drawRect(b.left, b.top, b.right, b.bottom, paint);
                paint.setShader(new LinearGradient(0, b.top, 0, b.top + b.height() * 0.35f, 0x80080502, 0x00000000, Shader.TileMode.CLAMP));
                c.drawRect(b.left, b.top, b.right, b.bottom, paint);
            }
        };
    }
    /** Torn parchment, as under the game's hints. */
    static Drawable parchment(float dp) {
        return new Drawn(dp) {
            private Path edge; private int w, h;
            private void tear(Path p, java.util.Random r, float x0, float y0, float x1, float y1) {
                int n = Math.max(4, (int) (Math.hypot(x1 - x0, y1 - y0) / (7 * dp)));
                float wave = 0;
                for (int i = 1; i <= n; ++i) {
                    float f = i / (float) n;
                    wave = wave * 0.6f + (r.nextFloat() - 0.5f) * 3.4f * dp;
                    float out = i == n ? 0 : wave + (r.nextInt(9) == 0 ? -2.5f * dp : 0);
                    p.lineTo(x0 + (x1 - x0) * f + (y1 != y0 ? out : 0), y0 + (y1 - y0) * f + (x1 != x0 ? out : 0));
                }
            }
            @Override public void draw(Canvas c) {
                Rect b = getBounds();
                if (edge == null || w != b.width() || h != b.height()) {
                    w = b.width(); h = b.height();
                    java.util.Random r = new java.util.Random(7);
                    float m = 4 * dp;
                    edge = new Path(); edge.moveTo(m, m);
                    tear(edge, r, m, m, w - m, m); tear(edge, r, w - m, m, w - m, h - m); tear(edge, r, w - m, h - m, m, h - m); tear(edge, r, m, h - m, m, m);
                    edge.close();
                }
                c.save();
                c.translate(b.left, b.top);
                line(0x40000000, 6 * dp); c.drawPath(edge, paint);
                paint.setStyle(Paint.Style.FILL); paint.setColor(0xFFFFFFFF);
                paint.setShader(new LinearGradient(0, 0, w * 0.4f, h, 0xFFDCC08C, 0xFFC9A468, Shader.TileMode.CLAMP));
                c.drawPath(edge, paint);
                c.clipPath(edge);
                for (int i = 0; i < 6; ++i) { line(0x186B3F16, (4 + 5 * i) * dp); c.drawPath(edge, paint); }
                java.util.Random r = new java.util.Random(11);
                fill(0x126B3F16);
                for (int i = 0; i < w * h / (900 * dp * dp); ++i) c.drawCircle(r.nextFloat() * w, r.nextFloat() * h, (1 + 5 * r.nextFloat() * r.nextFloat()) * dp, paint);
                line(0xA05A3312, 1.1f * dp); c.drawPath(edge, paint);
                c.restore();
            }
        };
    }

    /** An engraved sun, in units: long pointed rays of uneven length, a halo ring with its marks. */
    private static void sun(Canvas c, Paint paint, float r, int rays) {
        java.util.Random k = new java.util.Random(5);
        Path all = new Path(), half = new Path(), ribs = new Path();
        for (int pass = 0; pass < 2; ++pass) for (int i = 0; i < rays; ++i) {              // the longer ones in front of the shorter
            double a = 2 * Math.PI * (i + 0.5 * pass) / rays + (k.nextFloat() - 0.5f) * 0.08f, w = Math.PI / rays * 1.25;
            float far = r * (pass == 0 ? 0.68f + 0.12f * k.nextFloat() : i % 3 == 0 ? 1 : 0.76f + 0.18f * k.nextFloat()), in = r * 0.42f;
            float tx = (float) Math.cos(a) * far, ty = (float) Math.sin(a) * far, mx = (float) Math.cos(a) * in, my = (float) Math.sin(a) * in;
            float lx = (float) Math.cos(a - w) * in, ly = (float) Math.sin(a - w) * in, hx = (float) Math.cos(a + w) * in, hy = (float) Math.sin(a + w) * in;
            all.moveTo(lx, ly); all.lineTo(tx, ty); all.lineTo(hx, hy); all.close();
            half.moveTo(mx, my); half.lineTo(tx, ty); half.lineTo(hx, hy); half.close();   // one side of each ray in shadow
            ribs.moveTo(mx, my); ribs.lineTo(tx, ty);
        }
        paint.setShader(null); paint.setStrokeJoin(Paint.Join.ROUND);
        paint.setStyle(Paint.Style.STROKE); paint.setColor(0x09FFE7A0); for (int i = 8; i > 0; --i) { paint.setStrokeWidth(r * 0.04f * i); c.drawPath(all, paint); }
        paint.setStyle(Paint.Style.FILL); paint.setColor(0xFFF2E2AC); c.drawPath(all, paint);
        paint.setColor(0x80B08A3C); c.drawPath(half, paint);
        paint.setStyle(Paint.Style.STROKE); paint.setColor(0xB05A431C); paint.setStrokeWidth(r * 0.014f); c.drawPath(all, paint); c.drawPath(ribs, paint);
        paint.setStyle(Paint.Style.FILL); paint.setColor(0xFF1B140B); c.drawCircle(0, 0, r * 0.47f, paint);
        paint.setStyle(Paint.Style.STROKE); paint.setColor(0xFFF7EAB8); paint.setStrokeWidth(r * 0.075f); c.drawCircle(0, 0, r * 0.44f, paint);
        paint.setColor(0xFFCDAE62); paint.setStrokeWidth(r * 0.03f); c.drawCircle(0, 0, r * 0.31f, paint);
        for (int i = 0; i < 24; ++i) {
            double a = 2 * Math.PI * i / 24;
            float in = r * (i % 3 == 0 ? 0.32f : 0.355f), out = r * 0.4f;
            c.drawLine((float) Math.cos(a) * in, (float) Math.sin(a) * in, (float) Math.cos(a) * out, (float) Math.sin(a) * out, paint);
        }
    }

    /** The heading of a page, after the logo: the sun, lines like blown hair behind the words, the lance under them. */
    static final class Title extends View {
        static final int HIGH = 78;
        private final float dp;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private String text = "";
        Title(Context c) { super(c); dp = c.getResources().getDisplayMetrics().density; setFocusable(false); setLayerType(LAYER_TYPE_HARDWARE, null); }
        void setText(String s) { text = s; setContentDescription(s); invalidate(); }
        @Override protected void onMeasure(int w, int h) { setMeasuredDimension(MeasureSpec.getSize(w), Math.round(HIGH * dp)); }
        @Override protected void onDraw(Canvas c) {
            GameFont f = GameFont.now();
            float size = 40, from = 66, room = getWidth() / dp - from - 40, wide = f.width(text, size, GameFont.LOGO);
            if (wide > room) { size *= room / wide; wide = room; }
            float end = from + wide;
            c.save();
            c.scale(dp, dp);
            c.save(); c.translate(39, 38); sun(c, paint, 40, 15); c.restore();

            java.util.Random k = new java.util.Random(3);                                       // the hair: out of the halo, over and under the words
            Path thick = new Path(), thin = new Path();
            float far = Math.max(230, end + 60);
            for (int i = 0; i < 34; ++i) {
                float t = i / 33f, y0 = 22 + 34 * t, x0 = 48 + 7 * k.nextFloat(), x1 = far * (0.6f + 0.4f * k.nextFloat()), y1 = 5 + 68 * t + 9 * (k.nextFloat() - 0.5f);
                float up = -26 + 34 * t + 9 * k.nextFloat(), sway = 22 * (k.nextFloat() - 0.4f);
                blade(i % 3 == 0 ? thick : thin, x0, y0, x0 + (x1 - x0) * 0.3f, y0 + up, x0 + (x1 - x0) * 0.62f, y1 + sway, x1, y1, i % 3 == 0 ? 2.2f : 1);
            }
            paint.setStyle(Paint.Style.FILL); paint.setColor(0xFFFFFFFF);
            paint.setShader(new LinearGradient(40, 0, far, 0, 0xE0D9BE80, 0x38B89A5A, Shader.TileMode.CLAMP)); c.drawPath(thin, paint);
            paint.setShader(new LinearGradient(40, 0, far, 0, 0xFFEBD8A0, 0x50C8AA68, Shader.TileMode.CLAMP)); c.drawPath(thick, paint);
            paint.setShader(null);

            Path p = new Path();                                                                // the lance: its head on the left, its shaft the line
            float y = 59;
            p.moveTo(0, y + 1.5f); p.lineTo(24, y - 2.6f); p.lineTo(31, y - 0.9f); p.lineTo(end + 26, y - 0.5f); p.lineTo(end + 26, y + 0.5f); p.lineTo(31, y + 1.3f); p.lineTo(25, y + 2.6f); p.close();
            p.addRect(33, y - 2.6f, 35, y + 2.8f, Path.Direction.CW); p.addRect(37, y - 2, 38.4f, y + 2.2f, Path.Direction.CW);
            paint.setStyle(Paint.Style.STROKE); paint.setColor(0xB01B140B); paint.setStrokeWidth(2.2f); c.drawPath(p, paint);
            paint.setStyle(Paint.Style.FILL); paint.setColor(PALE); c.drawPath(p, paint);

            c.translate(from, 53);
            Path words = f.line(text, size, GameFont.LOGO);
            paint.setStyle(Paint.Style.STROKE);                                                 // dark letters in their light, as in the logo
            paint.setColor(0x1CFFE6A4); for (int i = 12; i > 2; --i) { paint.setStrokeWidth(i * 1.05f); c.drawPath(words, paint); }
            paint.setColor(0xFFFFF6D6); paint.setStrokeWidth(2.3f); c.drawPath(words, paint);
            paint.setStyle(Paint.Style.FILL); paint.setColor(0xFF150D06); c.drawPath(words, paint);
            c.restore();
        }
    }

    /** One of the buttons as the game shows them, a small letter in a ring, and what it does. */
    static final class Hint extends View {
        private final float dp;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private String letter = "", what = "";
        Hint(Context c) { super(c); dp = c.getResources().getDisplayMetrics().density; setFocusable(false); setLayerType(LAYER_TYPE_HARDWARE, null); }
        void set(String letter, String what) { if (!letter.equals(this.letter) || !what.equals(this.what)) { this.letter = letter; this.what = what; setContentDescription(letter + ": " + what); requestLayout(); invalidate(); } }
        @Override protected void onMeasure(int w, int h) { setMeasuredDimension(Math.round(24 * dp + GameFont.now().width(what, 13 * dp, GameFont.PLAINLY)), Math.round(22 * dp)); }
        @Override protected void onDraw(Canvas c) {
            GameFont f = GameFont.now();
            float r = 8.2f * dp, y = getHeight() / 2f;
            paint.setStyle(Paint.Style.FILL); paint.setColor(0xF0F3E6BE); c.drawCircle(r + dp, y, r, paint);
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(dp); paint.setColor(0xFF8A6E3C); c.drawCircle(r + dp, y, r - 1.6f * dp, paint);
            c.save(); c.translate(r + dp - f.width(letter, 12 * dp, 0) / 2, y + 4 * dp); GameText.draw(c, f.line(letter, 12 * dp, 0), paint, INK, false, true, dp); c.restore();
            c.save(); c.translate(22 * dp, y + 4.4f * dp); GameText.draw(c, f.line(what, 13 * dp, 0), paint, SOFT, false, false, dp); c.restore();
        }
    }

    /** A short message over the game: ink on parchment. */
    static GameText sign(Context c) {
        float dp = c.getResources().getDisplayMetrics().density;
        GameText t = new GameText(c, 16, INK, GameFont.PLAINLY).plain().middle();
        t.setBackground(parchment(dp));
        t.setPadding(Math.round(26 * dp), Math.round(13 * dp), Math.round(26 * dp), Math.round(13 * dp));
        return t;
    }
    /** Words in the fine frame, over the game. */
    static GameText framed(Context c, int size, int way) {
        float dp = c.getResources().getDisplayMetrics().density;
        GameText t = new GameText(c, size, TEXT, way).middle();
        t.setBackground(box(dp, false));
        t.setPadding(Math.round(18 * dp), Math.round(9 * dp), Math.round(18 * dp), Math.round(9 * dp));
        return t;
    }
    private Look() { }
}
