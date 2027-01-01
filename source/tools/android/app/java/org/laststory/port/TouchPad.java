package org.laststory.port;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Rect;
import android.graphics.RectF;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * A controller on the touch screen, with the buttons of the Wii's Classic Controller: a b x y on the right and ZL just above a, for the
 * left thumb aims; L and ZR on the left; plus at the top, and beside it an eye that hides everything but itself and shows it again (no HOME and no minus: the game has no use for them). One more button, the wheel, opens this port's menu. Each button
 * shows what it does, with the game's own icons (GameIcons) where it has one, and its letter small beside it.
 * The sticks are not to be seen until a finger slides: anywhere on the left half for the left one, on the right half for the right one, but
 * for the buttons. The stick stands where that finger came down, comes along if it goes far, and is gone with it.
 * Of the cross only what the left stick cannot do is there: up, which opens the command mode, and left and right while aiming (the bolts).
 * With "Full D-Pad" (off at first) the whole cross stands there instead, all four directions, all the time: one icon, DOWN's number; a finger on it slides from arm to arm.
 * With "always" (sticks) they stand in a place of their own instead, to be seen all the time. The player may drag every icon elsewhere (edit).
 * A finger that began on one of a b x y may slide to the others; on any other button it holds that one until it is lifted, wherever it
 * drifts, and from ZL it may slide onto a and y besides: down onto a, it shoots. The wheel and the eye want a press of their own.
 * Nothing lies under a camera hole, in a round corner or where Android's own gestures begin (keepClear).
 */
final class TouchPad extends View {
    /** What is held now: bits in the order of NAMES, and the sticks, -1 to 1, up and right being more. */
    interface Told { void pad(int buttons, float lx, float ly, float rx, float ry); void menu(); void hidden(boolean now); }
    static final String[] NAMES = {"a", "b", "x", "y", "L", "R", "ZL", "ZR", "+", "-", "eye", "up", "down", "left", "right"};
    private static final int L = 4, R = 5, ZL = 6, ZR = 7, PLUS = 8, MINUS = 9, EYE = 10, UP = 11, DOWN = 12, LEFT = 13, RIGHT = 14, MENU = 15, LAST = 16;
    private static final int GOLD = 0xFFE9A0, NONE = -1, HAND = 7, DIVE = 2, SEEK = 11, GATHER = 18;       // fields of the action pictures
    private static final float REACH = 62, STICK = 138, KNOB = 74, APART = 150;       // APART: a b x y from their middle

    private final Told told;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private float size = 1, strength = 1;               // 0.85 to 1.15; 0.5 to 1.5
    private int held, act;                              // act: the field + 1 the game shows for a now, 0: none
    private boolean seek;                               // the game would show its hint for seeking
    private final java.util.HashMap<Integer, Integer> began = new java.util.HashMap<>();     // finger -> the button it came down on
    private boolean buzz;                               // a light vibration on a press
    private final int[] owner = {-1, -1};               // which finger has the left stick, the right one
    private final float[] at = new float[4];            // lx, ly, rx, ry; y down, as on the screen
    private final float[] base = new float[4];          // where the two sticks stand
    private final boolean[] slid = new boolean[2];      // their finger has moved: seen from then on

    /** Names for the settings file: the buttons, the wheel, the two sticks. */
    static final String[] KEYS = {"a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus", "eye", "up", "down", "left", "right", "wheel", "left-stick", "right-stick"};
    private final float[] dx = new float[LAST + 2], dy = new float[LAST + 2], big = new float[LAST + 2];          // how far the player moved each, in the units below; how large it is, 1 being as drawn
    private boolean fixed;                              // the sticks stay
    private boolean full;                               // the whole cross is there; its place and size are kept under "down"
    private static final float CROSS = 128;             // from its middle to the end of an arm
    /** Where the player has put the icons: "standard", or KEY:right,down,percent for each one changed. */
    private static final float LEAST = 0.6f, MOST = 2;
    static boolean valid(String v) {
        if (v.equals("standard")) return true;
        for (String one : v.split(" ")) if (!one.matches("[a-z-]+:-?\\d{1,4},-?\\d{1,4},\\d{2,3}") || key(one) < 0) return false;
        return true;
    }
    private static int key(String one) { return java.util.Arrays.asList(KEYS).indexOf(one.substring(0, one.indexOf(':'))); }
    void places(String v) {
        java.util.Arrays.fill(dx, 0); java.util.Arrays.fill(dy, 0); java.util.Arrays.fill(big, 1);
        if (!v.equals("standard") && valid(v)) for (String one : v.split(" ")) {
            String[] n = one.substring(one.indexOf(':') + 1).split(",");
            dx[key(one)] = Integer.parseInt(n[0]); dy[key(one)] = Integer.parseInt(n[1]); big[key(one)] = Math.max(LEAST, Math.min(MOST, Integer.parseInt(n[2]) / 100f));
        }
        invalidate();
    }
    String places() {
        StringBuilder s = new StringBuilder();
        for (int b = 0; b < KEYS.length; ++b) if (Math.round(dx[b]) != 0 || Math.round(dy[b]) != 0 || Math.round(big[b] * 100) != 100) s.append(s.length() > 0 ? " " : "").append(KEYS[b]).append(':').append(Math.round(dx[b])).append(',').append(Math.round(dy[b])).append(',').append(Math.round(big[b] * 100));
        return s.length() == 0 ? "standard" : s.toString();
    }
    void buzz(boolean on) { buzz = on; }
    private void tick() { if (buzz) performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP); }
    void sticks(boolean always) { if (fixed != always) { letGo(); fixed = always; } }

    void dpad(boolean whole) { if (full != whole) { letGo(); full = whole; } }

    TouchPad(Context c, Told told) { super(c); this.told = told; setFocusable(false); java.util.Arrays.fill(big, 1); }
    void look(float size, float strength) { this.size = size; this.strength = strength; invalidate(); }

    // ---- where things are, for a screen 1080 high; from the left edge, or with a minus from the right one
    private float unit() { return Math.min(getHeight() / 1080f, getWidth() / 1920f); }
    private float x(float v) { return v < 0 ? getWidth() - Math.max(0, edge[2] - 26 * size * unit()) + v * size * unit() : Math.max(0, edge[0] - 37 * size * unit()) + v * size * unit(); }      // (37 and 26: what is free beside the outermost icons)

    /** What the icons keep clear of, in pixels from the left, top, right and lower edge; and the round corners, from the upper left one
     *  with the clock: {x, y, radius} of each one's middle, or null. */
    private float[] edge = new float[4];
    private float[][] corner = new float[4][];
    void keepClear(float[] edge, float[][] corner) { this.edge = edge; this.corner = corner; invalidate(); }
    @Override public android.view.WindowInsets onApplyWindowInsets(android.view.WindowInsets i) {
        android.graphics.Insets hole = i.getInsetsIgnoringVisibility(android.view.WindowInsets.Type.displayCutout()), swipe = i.getInsetsIgnoringVisibility(android.view.WindowInsets.Type.systemGestures());
        float[] e = {Math.max(hole.left, swipe.left), Math.max(hole.top, swipe.top), Math.max(hole.right, swipe.right), Math.max(hole.bottom, swipe.bottom)};
        float[][] c = new float[4][];
        int[] which = {android.view.RoundedCorner.POSITION_TOP_LEFT, android.view.RoundedCorner.POSITION_TOP_RIGHT, android.view.RoundedCorner.POSITION_BOTTOM_RIGHT, android.view.RoundedCorner.POSITION_BOTTOM_LEFT};
        StringBuilder s = new StringBuilder();
        for (int k = 0; k < 4; ++k) {
            android.view.RoundedCorner r = i.getRoundedCorner(which[k]);
            if (r != null && r.getRadius() > 0) c[k] = new float[] {r.getCenter().x, r.getCenter().y, r.getRadius()};
            s.append(' ').append(r == null ? 0 : r.getRadius());
        }
        android.util.Log.i("laststory", "touch controller: keeps clear of" + (" " + Math.round(e[0]) + " " + Math.round(e[1]) + " " + Math.round(e[2]) + " " + Math.round(e[3])) + ", corners" + s);
        keepClear(e, c);
        return super.onApplyWindowInsets(i);
    }
    /** While the icons are to be seen, a stick may begin at the very edge: no Back by a swipe there. */
    private void edges() {
        int w = getWidth(), h = getHeight(), d = Math.round(48 * getResources().getDisplayMetrics().density);
        setSystemGestureExclusionRects(gone || w == 0 ? java.util.Collections.emptyList() : java.util.Arrays.asList(new Rect(0, 0, d, h), new Rect(w - d, 0, w, h)));
    }
    @Override protected void onSizeChanged(int w, int h, int ow, int oh) { super.onSizeChanged(w, h, ow, oh); edges(); }
    private float low(float v) { return getHeight() - v * size * unit(); }             // from the lower edge
    private float mid(float v) { return getWidth() / 2f + v * size * unit(); }
    private float s() { return size * unit() * grow; }
    private float grow = 1;                             // the icon being drawn or felt for: its own size, else 1
    private float grown(int b) { return big[b == LEFT ? UP : b]; }
    private float cx(int b) { place(b); return atX; }
    private float cy(int b) { place(b); return atY; }
    private float atX, atY;
    /** Its place: where the player wants it, but whole on the screen and clear of all that is to be kept clear. */
    private void place(int b) {
        int k = b == LEFT ? UP : b;
        float w = room(b), h = b == R ? 50 * size * unit() * grown(b) : w;
        atX = Math.max(edge[0] + w, Math.min(getWidth() - edge[2] - w, homeX(b) + dx[k] * size * unit()));
        atY = Math.max(edge[1] + h, Math.min(getHeight() - edge[3] - h, homeY(b) + dy[k] * size * unit()));
        for (int c = 0; c < 4; ++c) {
            float[] q = corner[c];
            if (q == null || (c == 0 || c == 3 ? atX >= q[0] : atX <= q[0]) || (c < 2 ? atY >= q[1] : atY <= q[1])) continue;
            float d = far(atX - q[0], atY - q[1]), most = Math.max(0, q[2] - w);
            if (d > most) { atX = q[0] + (atX - q[0]) * most / d; atY = q[1] + (atY - q[1]) * most / d; }
        }
    }
    private float room(int b) { return (b >= LAST ? STICK : b == DOWN ? CROSS + 6 : b == R ? 104 : round(b) ? REACH + 6 : 38) * size * unit() * grown(b); }
    private float homeX(int b) {
        switch (b) {
            case LAST: return x(470); case LAST + 1: return x(-600);
            case 0: return x(-255 + APART); case 1: case 2: return x(-255); case 3: return x(-255 - APART);
            case L: case UP: case LEFT: return x(105); case ZR: case RIGHT: return x(265); case ZL: return x(-105); case R: return x(-130);
            case DOWN: return x(185); case EYE: return mid(-150); case PLUS: return mid(-50); default: return mid(90);
        }
    }
    private float homeY(int b) {
        switch (b) {
            case LAST: case LAST + 1: return low(215);
            case 0: case 3: return low(430); case 1: return low(430 - APART); case 2: return low(430 + APART);
            case L: case ZR: return low(440); case R: return low(870); case ZL: return low(692);
            case UP: case LEFT: case RIGHT: return low(275); case DOWN: return low(205);
            default: return 84 * size * unit();
        }
    }
    /** Is it there now? The two arrows only while aiming, in the place of the one for the command mode; or the whole cross for all of them. */
    private boolean there(int b) { return b == MINUS || (b == DOWN) != full && (b == UP || b >= DOWN && b <= RIGHT) ? false : editing ? b != LEFT : gone ? b == EYE : b == UP ? !on(ZL) : b == LEFT || b == RIGHT ? on(ZL) : true; }
    private boolean gone, still;                        // all but the eye is hidden; still: until every finger has let go, nothing is pressed
    boolean gone() { return gone; }
    void hide(boolean now) { if (gone != now) { letGo(); gone = now; still = true; edges(); invalidate(); told.hidden(now); } }
    private static boolean round(int b) { return b <= ZR && b != R || b >= UP && b <= RIGHT; }

    // ---- drawing
    private int light(int alpha) { return Math.min(255, Math.round(alpha * strength)) << 24 | 0xF7F3E8; }
    private int shade(int alpha) { return Math.min(255, Math.round(alpha * strength)) << 24 | 0x14100A; }
    /** A body with a dark line around its light one, so that it is seen on dark and on bright ground. */
    private void body(Canvas c, Path p, boolean down) {
        paint.setStyle(Paint.Style.FILL); paint.setColor(down ? light(0xA0) : shade(0x48)); c.drawPath(p, paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(7 * s()); paint.setColor(shade(0x50)); c.drawPath(p, paint);
        paint.setStrokeWidth(3.2f * s()); paint.setColor(light(0xB4)); c.drawPath(p, paint);
    }
    private static Path circle(float x, float y, float r) { Path p = new Path(); p.addCircle(x, y, r, Path.Direction.CW); return p; }
    /** A bar with round ends. */
    private static Path pill(float x, float y, float w, float h, float r) {
        float l = x - w, t = y - h, rr = x + w, b = y + h, k = r * 0.45f;
        Path p = new Path();
        p.moveTo(l + r, t); p.lineTo(rr - r, t); p.cubicTo(rr - k, t, rr, t + k, rr, t + r); p.lineTo(rr, b - r); p.cubicTo(rr, b - k, rr - k, b, rr - r, b);
        p.lineTo(l + r, b); p.cubicTo(l + k, b, l, b - k, l, b - r); p.lineTo(l, t + r); p.cubicTo(l, t + k, l + k, t, l + r, t); p.close();
        return p;
    }
    private void word(Canvas c, String w, float x, float y, float high, boolean down) {
        GameFont f = GameFont.now();
        c.save();
        c.translate(x - f.width(w, high, 0) / 2, y + high * 0.33f);
        Path p = f.line(w, high, 0);
        if (!down) { paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(4 * s()); paint.setColor(shade(0x70)); c.drawPath(p, paint); }
        paint.setStyle(Paint.Style.FILL); paint.setColor(down ? shade(0xF0) : light(0xE0)); c.drawPath(p, paint);
        c.restore();
    }
    /** A round button: dark glass in the game's own ring. */
    private void round(Canvas c, GameIcons g, float x, float y, boolean down) {
        if (g == null) { body(c, circle(x, y, REACH * s()), down); return; }
        paint.setStyle(Paint.Style.FILL); paint.setColor(down ? light(0xA0) : shade(0x58)); c.drawCircle(x, y, (REACH - 1) * s(), paint);
        icon(c, g.ring, 0, 0, 256, x + 2 * s(), y + 2 * s(), REACH * 2.7f * s(), shade(0x90));
        icon(c, g.ring, 0, 0, 256, x, y, REACH * 2.7f * s(), light(0xF0));
    }
    private final Rect from = new Rect();
    private final RectF to = new RectF();
    private void icon(Canvas c, Bitmap b, int left, int top, int wide, float x, float y, float size, int color) {
        from.set(left, top, left + wide, top + wide);
        to.set(x - size / 2, y - size / 2, x + size / 2, y + size / 2);
        look.setColorFilter(new PorterDuffColorFilter(color | 0xFF000000, PorterDuff.Mode.SRC_IN)); look.setAlpha(color >>> 24);
        c.drawBitmap(b, from, to, look);
    }
    private final Paint look = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    /** The button's letter, small, on its lower right edge. */
    private void badge(Canvas c, String w, float x, float y) {
        paint.setStyle(Paint.Style.FILL); paint.setColor(shade(0xB0)); c.drawCircle(x, y, 19 * s(), paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.8f * s()); paint.setColor(light(0xA0)); c.drawCircle(x, y, 19 * s(), paint);
        word(c, w, x, y, (w.length() > 1 ? 19 : 26) * s(), false);
    }
    // the three the game has no icon for, in the manner of its others
    private void shield(Canvas c, float x, float y, float r, int color, boolean down) {
        paint.setStyle(Paint.Style.FILL); paint.setColor(color);
        c.drawPath(shieldPath(x, y, r), paint);
        Path p = new Path();                                                 // its inner edge and boss, cut dark
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(r * 0.1f); paint.setColor(down ? light(0xC0) : shade(0xC0)); c.drawPath(shieldPath(x, y, r * 0.76f), paint);
        p.moveTo(x, y - r * 0.5f); p.lineTo(x + r * 0.15f, y - r * 0.05f); p.lineTo(x, y + r * 0.55f); p.lineTo(x - r * 0.15f, y - r * 0.05f); p.close();
        p.moveTo(x - r * 0.42f, y - r * 0.08f); p.lineTo(x, y - r * 0.2f); p.lineTo(x + r * 0.42f, y - r * 0.08f); p.lineTo(x, y + r * 0.04f); p.close();
        paint.setStyle(Paint.Style.FILL); c.drawPath(p, paint);
    }
    private static Path shieldPath(float x, float y, float r) {
        Path p = new Path();
        p.moveTo(x, y - r); p.cubicTo(x + r * 0.3f, y - r * 0.78f, x + r * 0.6f, y - r * 0.72f, x + r * 0.86f, y - r * 0.76f);
        p.cubicTo(x + r * 0.92f, y + r * 0.15f, x + r * 0.55f, y + r * 0.72f, x, y + r); p.cubicTo(x - r * 0.55f, y + r * 0.72f, x - r * 0.92f, y + r * 0.15f, x - r * 0.86f, y - r * 0.76f);
        p.cubicTo(x - r * 0.6f, y - r * 0.72f, x - r * 0.3f, y - r * 0.78f, x, y - r); p.close();
        return p;
    }
    private void arrow(Canvas c, float x, float y, float r, int color) {     // back
        Path p = new Path();
        p.moveTo(x - r, y - r * 0.22f); p.lineTo(x - r * 0.25f, y - r * 0.85f); p.lineTo(x - r * 0.25f, y - r * 0.45f);
        p.cubicTo(x + r * 0.55f, y - r * 0.45f, x + r, y - r * 0.05f, x + r * 0.85f, y + r * 0.8f);
        p.cubicTo(x + r * 0.65f, y + r * 0.25f, x + r * 0.3f, y + r * 0.02f, x - r * 0.25f, y + r * 0.02f); p.lineTo(x - r * 0.25f, y + r * 0.42f); p.close();
        paint.setStyle(Paint.Style.FILL); paint.setColor(color); c.drawPath(p, paint);
    }
    private void list(Canvas c, float x, float y, float r, int color) {      // the main menu: its stone tablet with lines
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(r * 0.13f); paint.setColor(color); c.drawPath(pill(x, y, r * 0.78f, r, r * 0.16f), paint);
        paint.setStyle(Paint.Style.FILL);
        c.drawRect(x - r * 0.5f, y - r * 0.72f, x + r * 0.5f, y - r * 0.42f, paint);
        for (int i = 0; i < 3; ++i) c.drawRect(x - r * 0.5f, y + (-0.18f + 0.32f * i) * r, x + r * 0.5f, y + (-0.06f + 0.32f * i) * r, paint);
    }
    /** Struck through while a press would hide the icons. */
    private void eye(Canvas c, float x, float y, float r, int color) {
        Path p = new Path();
        p.moveTo(x - r, y); p.cubicTo(x - r * 0.5f, y - r * 0.8f, x + r * 0.5f, y - r * 0.8f, x + r, y); p.cubicTo(x + r * 0.5f, y + r * 0.8f, x - r * 0.5f, y + r * 0.8f, x - r, y); p.close();
        paint.setStrokeJoin(Paint.Join.ROUND); paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(r * 0.15f); paint.setColor(color); c.drawPath(p, paint);
        paint.setStyle(Paint.Style.FILL); c.drawCircle(x, y, r * 0.3f, paint);
        if (gone) return;
        p = new Path(); p.moveTo(x - r * 0.72f, y + r * 0.78f); p.lineTo(x + r * 0.72f, y - r * 0.78f);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(r * 0.15f); c.drawPath(p, paint);
    }
    /** The cross, small, with the arm that is meant filled. */
    private void cross(Canvas c, float x, float y, float r, int b, int color) {
        float a = r * 0.34f;
        c.save(); c.translate(x, y); c.rotate(b == LEFT ? -90 : b == RIGHT ? 90 : 0);
        Path p = new Path();
        p.moveTo(-a, -r); p.lineTo(a, -r); p.lineTo(a, -a); p.lineTo(r, -a); p.lineTo(r, a); p.lineTo(a, a); p.lineTo(a, r); p.lineTo(-a, r); p.lineTo(-a, a); p.lineTo(-r, a); p.lineTo(-r, -a); p.lineTo(-a, -a); p.close();
        paint.setStrokeJoin(Paint.Join.ROUND); paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(r * 0.09f); paint.setColor(color); c.drawPath(p, paint);
        paint.setStyle(Paint.Style.FILL); c.drawRect(-a, -r, a, -a * 0.6f, paint);
        c.restore();
    }
    /** The whole cross, with an arrow on each arm; the one that is pressed is light. */
    private void whole(Canvas c, float x, float y, float s) {
        float r = CROSS * s, a = r * 0.34f, k = r * 0.12f;
        Path p = new Path();
        for (int i = 0; i < 4; ++i) {                                         // one arm after the other, with round corners, by quarter turns
            float ux = i == 0 ? 0 : i == 1 ? 1 : i == 2 ? 0 : -1, uy = i == 0 ? -1 : i == 1 ? 0 : i == 2 ? 1 : 0, vx = -uy, vy = ux;      // outwards, and to the arm's right
            float[][] q = {{a, -a}, {r - k, -a}, {r, -a}, {r, -a + k}, {r, a - k}, {r, a}, {r - k, a}, {a, a}};
            for (int n = 0; n < q.length; ++n) {
                float px = x + ux * q[n][0] + vx * q[n][1], py = y + uy * q[n][0] + vy * q[n][1];
                if (n == 2 || n == 5) { float[] z = q[n + 1]; p.quadTo(px, py, x + ux * z[0] + vx * z[1], y + uy * z[0] + vy * z[1]); ++n; }
                else if (i == 0 && n == 0) p.moveTo(px, py); else p.lineTo(px, py);
            }
        }
        p.close();
        body(c, p, false);
        for (int b = UP; b <= RIGHT; ++b) {
            c.save(); c.translate(x, y); c.rotate(b == UP ? 0 : b == RIGHT ? 90 : b == DOWN ? 180 : 270);
            if (on(b)) { paint.setStyle(Paint.Style.FILL); paint.setColor(light(0xA0)); c.drawRect(-a + 3 * s, -r + 3 * s, a - 3 * s, -a, paint); }
            Path t = new Path(); t.moveTo(0, -r * 0.84f); t.lineTo(r * 0.17f, -r * 0.56f); t.lineTo(-r * 0.17f, -r * 0.56f); t.close();
            paint.setStyle(Paint.Style.FILL); paint.setColor(on(b) ? shade(0xF0) : light(0xE6)); c.drawPath(t, paint);
            c.restore();
        }
    }
    /** What the game shows now (GameActivity.prompts). */
    void hint(int now) {
        boolean s = (now & 256) != 0; int a = now & 31;
        if (s != seek || a != act) { seek = s; act = a; invalidate(); }
    }
    private boolean on(int b) { return (held & 1 << b) != 0; }
    @Override protected void onDraw(Canvas c) {
        if (editing) c.drawColor(0x78000000);
        float s = s(), x, y;
        GameIcons g = GameIcons.now();
        for (int b = 0; b <= RIGHT; ++b) {
            if (b >= PLUS && b <= EYE || !there(b)) continue;
            grow = grown(b); s = s();
            x = cx(b); y = cy(b);
            if (b == DOWN) { whole(c, x, y, s); continue; }
            boolean round = round(b), down = on(b);
            float beat = b == ZL && seek && !down ? (float) (0.5 + 0.5 * Math.sin(android.os.SystemClock.uptimeMillis() / 1000.0 * 2 * Math.PI / 0.9)) : -1;
            if (beat >= 0) {                                              // the hint: gold light that comes and goes
                paint.setStyle(Paint.Style.STROKE); paint.setColor(Math.round(200 * (1 - beat)) << 24 | GOLD); paint.setStrokeWidth(5 * s);
                c.drawCircle(x, y, (REACH + 6 + 26 * beat) * s, paint);
                paint.setStyle(Paint.Style.FILL); paint.setColor(Math.round(40 + 70 * beat) << 24 | GOLD); c.drawCircle(x, y, REACH * s, paint);
            }
            if (round) round(c, g, x, y, down); else body(c, pill(x, y, 100 * s, 46 * s, 32 * s), down);
            int ink = down ? shade(0xF0) : beat >= 0 ? 0xFF000000 | GOLD : light(0xE6);
            float big = (round ? 1.36f + (beat > 0 ? 0.1f * beat : 0) : 1.3f) * REACH * s;
            int field = b == 0 ? act > 0 ? act - 1 : HAND : b == 3 ? DIVE : b == ZL ? SEEK : b == L ? GATHER : NONE;
            if (field != NONE && g != null) icon(c, g.actions, field % 4 * 64, field / 4 * 64, 64, x, y, big, ink);
            else if (b == R || b == ZR) shield(c, x, y, 34 * s, ink, down);
            else if (b >= UP) cross(c, x, y, 34 * s, b, ink);
            else if (b == 1) arrow(c, x, y, 32 * s, ink);
            else if (b == 2) list(c, x, y, 30 * s, ink);
            else word(c, NAMES[b], x, y, 54 * s, down);
            if (b < UP && (g != null || b == 1 || b == 2 || b == R || b == ZR)) badge(c, NAMES[b], x + (round ? 47 : 88) * s, y + (round ? 47 : 38) * s);
        }
        for (int b = PLUS; b <= EYE; ++b) {
            if (!there(b)) continue;
            grow = grown(b); s = s();
            x = cx(b); y = cy(b);
            body(c, circle(x, y, 34 * s), on(b));
            if (b == EYE) { eye(c, x, y, 21 * s, on(b) ? shade(0xF0) : light(gone ? 0x90 : 0xE0)); continue; }
            Path p = new Path();
            p.addRect(x - 14 * s, y - 2.6f * s, x + 14 * s, y + 2.6f * s, Path.Direction.CW);
            if (b == PLUS) p.addRect(x - 2.6f * s, y - 14 * s, x + 2.6f * s, y + 14 * s, Path.Direction.CW);
            paint.setStyle(Paint.Style.FILL); paint.setColor(on(b) ? shade(0xF0) : light(0xE0)); c.drawPath(p, paint);
        }
        if (gone && !editing) { grow = 1; return; }
        grow = grown(MENU); s = s();
        x = cx(MENU); y = cy(MENU);                                          // the port's own menu: a wheel
        body(c, circle(x, y, 34 * s), on(MENU));
        Path wheel = new Path();
        for (int i = 0; i < 32; ++i) {
            double way = (i + 0.5) * Math.PI / 16; float far = (i % 4 < 2 ? 20 : 14.5f) * s;
            if (i == 0) wheel.moveTo(x + far * (float) Math.cos(way), y + far * (float) Math.sin(way)); else wheel.lineTo(x + far * (float) Math.cos(way), y + far * (float) Math.sin(way));
        }
        wheel.close();
        wheel.addCircle(x, y, 6.5f * s, Path.Direction.CW);
        wheel.setFillType(Path.FillType.EVEN_ODD);
        paint.setStyle(Paint.Style.FILL); paint.setColor(on(MENU) ? shade(0xF0) : light(0xE0)); c.drawPath(wheel, paint);

        if (seek && !on(ZL)) postInvalidateDelayed(33);
        for (int k = 0; k < 2; ++k) {
            boolean stays = fixed && (owner[k] < 0 || !slid[k]);
            if (!stays && (owner[k] < 0 || !slid[k])) continue;
            grow = grown(LAST + k); s = s();
            x = stays || fixed ? cx(LAST + k) : base[2 * k]; y = stays || fixed ? cy(LAST + k) : base[2 * k + 1];
            paint.setStyle(Paint.Style.FILL); paint.setColor(shade(0x30)); c.drawCircle(x, y, STICK * s, paint);
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(2.4f * s); paint.setColor(light(0x70)); c.drawCircle(x, y, STICK * s, paint);
            float kx = x + at[2 * k] * (STICK - 30) * s, ky = y + at[2 * k + 1] * (STICK - 30) * s;
            body(c, circle(kx, ky, KNOB * s), owner[k] >= 0);
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(2.4f * s); paint.setColor(light(0x60)); c.drawCircle(kx, ky, (KNOB - 16) * s, paint);
        }
        grow = 1;
        if (editing) editPage(c);
    }

    // ---- moving the icons: one finger drags one of them; the words in the middle end it
    interface Moved { void done(String places); }
    private boolean editing;
    private Moved moved;
    private int drag = -1;
    private float offX, offY;
    void edit(Moved then) { letGo(); editing = true; moved = then; drag = chosen = -1; invalidate(); }
    boolean editing() { return editing; }
    void finish() { if (!editing) return; editing = false; drag = -1; Moved m = moved; moved = null; invalidate(); if (m != null) m.done(places()); }
    private int chosen = -1;                            // the icon that the slider means
    private static final String[] WORDS = {"Done", "All back"};
    private static final float RAIL = 320;              // half the slider's length
    private float railY() { return getHeight() / 2f - 60 * unit(); }
    private void slide(float x) { big[chosen] = Math.round((LEAST + (MOST - LEAST) * Math.max(0, Math.min(1, ((x - getWidth() / 2f) / unit() + RAIL) / (2 * RAIL)))) * 20) / 20f; }
    private float wordX(int i) { return getWidth() / 2f + (i == 0 ? -170 : 170) * unit(); }
    private float wordY() { return getHeight() / 2f + 70 * unit(); }
    private void editPage(Canvas c) {
        float u = unit();
        if (chosen >= 0) {
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(5 * u); paint.setColor(0xFF000000 | GOLD);
            c.drawCircle(cx(chosen), cy(chosen), (chosen >= LAST ? STICK + 8 : chosen == DOWN ? CROSS + 14 : chosen == R ? 114 : round(chosen) ? REACH + 14 : 46) * s() * grown(chosen), paint);
        }
        for (int i = 0; i < 2; ++i) {
            paint.setStyle(Paint.Style.FILL); paint.setColor(0xE0181208); Path p = pill(wordX(i), wordY(), 150 * u, 52 * u, 26 * u); c.drawPath(p, paint);
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(3.5f * u); paint.setColor(0xFFD9B45A); c.drawPath(p, paint);
            label(c, Words.of(WORDS[i]), wordX(i), wordY(), 46 * u, 266 * u, 0xFFF6F0DC);
        }
        boolean can = chosen >= 0;                       // the slider: faint until an icon is chosen
        float mid = getWidth() / 2f, y = railY(), at = mid + RAIL * u * (can ? 2 * (big[chosen] - LEAST) / (MOST - LEAST) - 1 : 2 * (1 - LEAST) / (MOST - LEAST) - 1);
        int gold = can ? 0xFFD9B45A : 0x60D9B45A;
        paint.setStyle(Paint.Style.FILL); paint.setColor(0xE0181208); c.drawPath(pill(mid, y, (RAIL + 40) * u, 40 * u, 26 * u), paint);
        paint.setColor(can ? 0xFF6B5A34 : 0x606B5A34); c.drawRect(mid - RAIL * u, y - 5 * u, mid + RAIL * u, y + 5 * u, paint);
        paint.setColor(gold); c.drawRect(mid - RAIL * u, y - 5 * u, at, y + 5 * u, paint);
        c.drawCircle(at, y, 27 * u, paint);
        paint.setColor(can ? 0xFFF6F0DC : 0x60F6F0DC); c.drawCircle(at, y, 13 * u, paint);
        label(c, can ? Math.round(big[chosen] * 100) + "%" : Words.of("Size"), mid + (RAIL + 115) * u, y, 40 * u, 140 * u, can ? 0xFFF6F0DC : 0x90F6F0DC);
        label(c, Words.of("Drag an icon to move it. Tap one, then slide to size it."), getWidth() / 2f, getHeight() / 2f - 165 * u, 38 * u, getWidth() * 0.94f, 0xFFF6F0DC);
    }
    private void label(Canvas c, String w, float x, float y, float high, float most, int color) {
        GameFont f = GameFont.now();
        high *= Math.min(1, most / f.width(w, high, 0));
        c.save(); c.translate(x - f.width(w, high, 0) / 2, y + high * 0.33f);
        paint.setStyle(Paint.Style.FILL); paint.setColor(color); c.drawPath(f.line(w, high, 0), paint);
        c.restore();
    }
    private boolean editTouch(MotionEvent e) {
        int what = e.getActionMasked(); float x = e.getX(0), y = e.getY(0);
        if (what == MotionEvent.ACTION_DOWN) {
            if (chosen >= 0 && Math.abs(x - getWidth() / 2f) < (RAIL + 50) * unit() && Math.abs(y - railY()) < 55 * unit()) { drag = -3; slide(x); invalidate(); return true; }
            for (int i = 0; i < 2; ++i) if (Math.abs(x - wordX(i)) < 160 * unit() && Math.abs(y - wordY()) < 62 * unit()) {
                tick();
                drag = -1;
                if (i == 1) { places("standard"); chosen = -1; }
                else drag = -2;                    // it ends on letting go, so that the game gets no half of this touch
                return true;
            }
            int b = under(x, y);
            drag = b != 0 ? Integer.numberOfTrailingZeros(b) : -1;
            for (int k = 0; fixed && drag < 0 && k < 2; ++k) if (far(x - cx(LAST + k), y - cy(LAST + k)) < STICK * s() * grown(LAST + k)) drag = LAST + k;
            chosen = drag;
            if (drag >= 0) { offX = cx(drag) - x; offY = cy(drag) - y; tick(); }
        } else if (what == MotionEvent.ACTION_MOVE && drag == -3) slide(x);
        else if (what == MotionEvent.ACTION_MOVE && drag >= 0) {
            dx[drag] = (x + offX - homeX(drag)) / (size * unit()); dy[drag] = (y + offY - homeY(drag)) / (size * unit());
            dx[drag] = (cx(drag) - homeX(drag)) / (size * unit()); dy[drag] = (cy(drag) - homeY(drag)) / (size * unit());        // no further than the screen
        } else if (what == MotionEvent.ACTION_UP || what == MotionEvent.ACTION_CANCEL) {
            boolean end = drag == -2 && what == MotionEvent.ACTION_UP;
            drag = -1;
            if (end) finish();
        }
        invalidate();
        return true;
    }

    // ---- fingers
    private static float far(float x, float y) { return (float) Math.hypot(x, y); }
    private static final int FACE = 15;                 // a b x y
    /** What this finger holds, by where it came down and where it is. */
    private int holds(int id, float x, float y) {
        Integer b = began.get(id);
        if (b == null || b <= 3) return under(x, y) & FACE;
        if (b == ZL) return 1 << ZL | under(x, y) & (1 | 1 << 3);        // a, to shoot, and y, for a weak point
        return b == DOWN ? arm(x, y) : 1 << b;
    }
    /** The arm of the whole cross on this side of its middle: one at a time, as the game's menus want it; in the very middle none. */
    private int arm(float x, float y) {
        float ax = x - cx(DOWN), ay = y - cy(DOWN);
        if (far(ax, ay) < CROSS * 0.2f * size * unit() * grown(DOWN)) return 0;
        return 1 << (Math.abs(ax) > Math.abs(ay) ? ax < 0 ? LEFT : RIGHT : ay < 0 ? UP : DOWN);
    }
    /** What a finger at this place holds: some of the buttons' bits. */
    private int under(float x, float y) {
        float s = s();
        int best = -1; float near = 1.35f;                                       // the nearest one, a little beyond its edge too
        for (int b = 0; b < LAST; ++b) {
            if (!there(b)) continue;
            s = size * unit() * grown(b);
            boolean round = round(b);
            float wide = b == DOWN ? CROSS * 0.83f : round ? REACH : b == R ? 100 : 38, high = round ? REACH : b == R ? 50 : 38;
            float d = round ? far(x - cx(b), y - cy(b)) / (wide * s) : Math.max(Math.abs(x - cx(b)) / (wide * s), Math.abs(y - cy(b)) / (high * s));
            if (d < near) { near = d; best = b; }
        }
        return best < 0 ? 0 : 1 << best;
    }
    private void stick(int k, float x, float y) {
        if (fixed) { base[2 * k] = cx(LAST + k); base[2 * k + 1] = cy(LAST + k); }
        float r = (STICK - 30) * s() * grown(LAST + k), dx = (x - base[2 * k]) / r, dy = (y - base[2 * k + 1]) / r, d = far(dx, dy);
        if (!slid[k] && d < 0.12f) return;
        slid[k] = true;
        if (d > 1.5f && !fixed) { base[2 * k] += dx * (1 - 1.5f / d) * r; base[2 * k + 1] += dy * (1 - 1.5f / d) * r; }       // it comes along
        if (d > 1) { dx /= d; dy /= d; }
        at[2 * k] = dx; at[2 * k + 1] = dy;
    }
    /** All fingers gone, as when a page opens over it. */
    void letGo() { began.clear(); owner[0] = owner[1] = -1; java.util.Arrays.fill(at, 0); tell(0); }
    private void tell(int now) {
        int fresh = now & ~held;
        held = now;
        if (fresh != 0) tick();
        told.pad(held & (1 << MENU) - 1 & ~(1 << EYE), out(at[0], at[1]), 0f - out(at[1], at[0]), out(at[2], at[3]), 0f - out(at[3], at[2]));
        if ((fresh & 1 << EYE) != 0) { hide(!gone); return; }
        if ((fresh & 1 << MENU) != 0) { letGo(); told.menu(); }
        invalidate();
    }
    /** A small rest in the middle, the remaining way whole. */
    private static float out(float v, float other) { float d = far(v, other); return d < 0.12f ? 0 : v * (d - 0.12f) / 0.88f / d; }
    @Override public boolean onTouchEvent(MotionEvent e) {
        if (editing) return editTouch(e);
        int what = e.getActionMasked(), one = e.getActionIndex();
        if (what == MotionEvent.ACTION_DOWN) { still = false; if (gone && under(e.getX(0), e.getY(0)) == 0) return false; }        // hidden: the finger is not ours
        if (still) { if (what == MotionEvent.ACTION_CANCEL || what == MotionEvent.ACTION_UP) still = false; return true; }
        if (gone && what != MotionEvent.ACTION_DOWN) return true;
        if (what == MotionEvent.ACTION_CANCEL || what == MotionEvent.ACTION_UP) { letGo(); return true; }
        if (what == MotionEvent.ACTION_DOWN || what == MotionEvent.ACTION_POINTER_DOWN)
            if (under(e.getX(one), e.getY(one)) == 0) {
                int k = e.getX(one) < getWidth() / 2f ? 0 : 1;
                if (fixed) for (k = 0; k < 2; ++k) if (far(e.getX(one) - cx(LAST + k), e.getY(one) - cy(LAST + k)) < (STICK + 50) * s() * grown(LAST + k)) break;
                if (k < 2 && owner[k] < 0) { owner[k] = e.getPointerId(one); slid[k] = false; base[2 * k] = e.getX(one); base[2 * k + 1] = e.getY(one); at[2 * k] = at[2 * k + 1] = 0; }
            }
        if (what == MotionEvent.ACTION_POINTER_UP)
            for (int k = 0; k < 2; ++k) if (owner[k] == e.getPointerId(one)) { owner[k] = -1; at[2 * k] = at[2 * k + 1] = 0; }
        if (what == MotionEvent.ACTION_DOWN) began.clear();
        if (what == MotionEvent.ACTION_DOWN || what == MotionEvent.ACTION_POINTER_DOWN) {
            int b = under(e.getX(one), e.getY(one));
            if (b != 0) began.put(e.getPointerId(one), Integer.numberOfTrailingZeros(b)); else began.remove(e.getPointerId(one));
        }
        if (what == MotionEvent.ACTION_POINTER_UP) began.remove(e.getPointerId(one));
        int now = 0;
        for (int i = 0; i < e.getPointerCount(); ++i) {
            int id = e.getPointerId(i);
            if (id == owner[0] || id == owner[1]) stick(id == owner[0] ? 0 : 1, e.getX(i), e.getY(i));
            else if (what != MotionEvent.ACTION_POINTER_UP || i != one) now |= holds(id, e.getX(i), e.getY(i));
        }
        tell(full ? now : now & ~((now & 1 << ZL) != 0 ? 1 << UP : 1 << LEFT | 1 << RIGHT));                // the bolts while aiming, else the command mode
        return true;
    }
}
