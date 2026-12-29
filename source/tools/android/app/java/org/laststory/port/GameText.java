package org.laststory.port;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.view.View;
import java.util.ArrayList;
import java.util.List;

/** Words in the game's own letters (GameFont), with a dark edge; or in ink, on parchment and on the bar of what is chosen. */
final class GameText extends View {
    private final float dp;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float size;                   // in points of the screen
    private final int way;                      // GameFont.PLAINLY, CAPS, LOGO
    private String text = "";
    private int color, least = 1;
    private boolean lit, plain, middle, turns;
    private List<String> lines = new ArrayList<>();
    private final List<Path> drawn = new ArrayList<>();
    private String brokenText; private float brokenRoom; private GameFont brokenFont;   // what the lines were made of

    GameText(Context c, int size, int color, int way) {
        super(c);
        dp = c.getResources().getDisplayMetrics().density;
        this.size = size * dp; this.color = color; this.way = way;
        setFocusable(false);
        setLayerType(LAYER_TYPE_HARDWARE, null);                // drawn once and kept: outlines are dear, and a list moves
    }
    private GameFont font() { return GameFont.now(); }

    void setText(String s) {
        if (s == null) s = "";
        if (s.equals(text)) return;
        text = s; brokenText = null;
        setContentDescription(s);
        requestLayout(); invalidate();
    }
    String getText() { return text; }
    void setMinLines(int n) { least = n; requestLayout(); }
    /** What is chosen: ink, with a little light around it. */
    GameText lit(boolean on) { if (lit != on) { lit = on; invalidate(); } return this; }
    /** Ink: no edge around the letters. */
    GameText plain() { plain = true; return this; }
    GameText middle() { middle = true; return this; }
    /** The two small arrows of a value that can be turned. */
    GameText turns() { turns = true; requestLayout(); return this; }

    private float high() { return size * 1.32f; }
    private float beside() { return turns && !text.isEmpty() ? size * 0.95f : 0; }
    private void fit(float room) {
        if (text.equals(brokenText) && room == brokenRoom && font() == brokenFont) return;
        lines = font().broken(text, size, room, way);
        drawn.clear();
        for (String l : lines) drawn.add(font().line(l, size, way));
        brokenText = text; brokenRoom = room; brokenFont = font();
    }
    @Override protected void onMeasure(int w, int h) {
        float side = getPaddingLeft() + getPaddingRight() + 2 * beside();
        int mode = MeasureSpec.getMode(w), most = MeasureSpec.getSize(w);
        fit(mode == MeasureSpec.UNSPECIFIED ? Float.MAX_VALUE : Math.max(size, most - side));
        float wide = 0;
        for (String l : lines) wide = Math.max(wide, font().width(l, size, way));
        int mine = (int) Math.ceil(wide + side), tall = (int) Math.ceil(Math.max(least, text.isEmpty() ? 0 : lines.size()) * high()) + getPaddingTop() + getPaddingBottom();
        setMeasuredDimension(mode == MeasureSpec.EXACTLY ? most : mode == MeasureSpec.AT_MOST ? Math.min(mine, most) : mine, resolveSize(tall, h));
    }
    @Override protected void onDraw(Canvas c) {
        if (text.isEmpty()) return;
        float y = getPaddingTop() + size * 0.98f;
        for (int i = 0; i < drawn.size(); ++i, y += high()) {
            float x = getPaddingLeft() + beside();
            if (middle) x = (getWidth() - font().width(lines.get(i), size, way)) / 2;
            c.save();
            c.translate(x, y);
            draw(c, drawn.get(i), paint, lit ? Look.INK : color, lit, plain, dp);
            c.restore();
        }
        if (beside() > 0) {
            float m = getPaddingTop() + size * 0.64f, r = size * 0.24f, left = getPaddingLeft() + size * 0.45f, right = getWidth() - getPaddingRight() - size * 0.45f;
            Path p = new Path();
            p.moveTo(left + r * 0.45f, m - r); p.lineTo(left - r * 0.45f, m); p.lineTo(left + r * 0.45f, m + r);
            p.moveTo(right - r * 0.45f, m - r); p.lineTo(right + r * 0.45f, m); p.lineTo(right - r * 0.45f, m + r);
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.8f * dp); paint.setColor(lit ? Look.INK : Look.GOLD);
            c.drawPath(p, paint);
        }
    }
    /** An outline of letters: light or a dark edge first, then the letters. */
    static void draw(Canvas c, Path p, Paint paint, int color, boolean lit, boolean plain, float dp) {
        paint.setStrokeJoin(Paint.Join.ROUND);
        paint.setStyle(Paint.Style.STROKE);
        if (lit) {
            paint.setColor(0x40FFFBE6); paint.setStrokeWidth(4 * dp); c.drawPath(p, paint);
            paint.setColor(0x70FFFBE6); paint.setStrokeWidth(2 * dp); c.drawPath(p, paint);
        } else if (!plain) {
            paint.setColor(0x50000000); paint.setStrokeWidth(3.2f * dp); c.drawPath(p, paint);
            paint.setColor(0xB0000000); paint.setStrokeWidth(1.5f * dp); c.drawPath(p, paint);
        }
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(color);
        c.drawPath(p, paint);
    }
}
