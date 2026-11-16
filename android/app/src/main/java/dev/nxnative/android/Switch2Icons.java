package dev.nxnative.android;

import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;

/** Line icons of the Switch 2 Home (dock, game sheet), drawn on a 24-unit grid in place of emoji */
final class Switch2Icons {
    private Switch2Icons() {}

    static final int PLUS = 0, FOLDER = 1, CHIP = 2, PERSON = 3, STORAGE = 4, GEAR = 5, PLAY = 6, SLIDERS = 7, SAVE = 8;

    static Drawable of(int kind, int color) { return new Icon(path(kind), color, kind == PLAY); }

    private static Path path(int kind) {
        Path p = new Path();
        switch (kind) {
            case PLUS: line(p, 12, 5, 12, 19); line(p, 5, 12, 19, 12); break;
            case FOLDER:
                p.moveTo(3, 8.5f); p.lineTo(3, 6.8f); p.quadTo(3, 5.5f, 4.3f, 5.5f); p.lineTo(9, 5.5f); p.lineTo(11, 7.5f); p.lineTo(19.7f, 7.5f);
                p.quadTo(21, 7.5f, 21, 8.8f); p.lineTo(21, 17.7f); p.quadTo(21, 19, 19.7f, 19); p.lineTo(4.3f, 19); p.quadTo(3, 19, 3, 17.7f); p.close();
                break;
            case CHIP:
                p.addRoundRect(7, 7, 17, 17, 1.6f, 1.6f, Path.Direction.CW);
                line(p, 10, 3.5f, 10, 7); line(p, 14, 3.5f, 14, 7); line(p, 10, 17, 10, 20.5f); line(p, 14, 17, 14, 20.5f);
                line(p, 3.5f, 10, 7, 10); line(p, 3.5f, 14, 7, 14); line(p, 17, 10, 20.5f, 10); line(p, 17, 14, 20.5f, 14);
                break;
            case PERSON:
                p.addCircle(12, 8.5f, 3.6f, Path.Direction.CW);
                p.moveTo(5, 20); p.cubicTo(6.2f, 16.4f, 9, 14.5f, 12, 14.5f); p.cubicTo(15, 14.5f, 17.8f, 16.4f, 19, 20);
                break;
            case STORAGE:
                p.addOval(5, 3.4f, 19, 8.6f, Path.Direction.CW);
                p.moveTo(5, 6); p.lineTo(5, 18); p.cubicTo(5, 19.4f, 8.1f, 20.6f, 12, 20.6f); p.cubicTo(15.9f, 20.6f, 19, 19.4f, 19, 18); p.lineTo(19, 6);
                p.moveTo(5, 12); p.cubicTo(5, 13.4f, 8.1f, 14.6f, 12, 14.6f); p.cubicTo(15.9f, 14.6f, 19, 13.4f, 19, 12);
                break;
            case GEAR:
                p.addCircle(12, 12, 3, Path.Direction.CW);
                line(p, 12, 2.8f, 12, 5.2f); line(p, 12, 18.8f, 12, 21.2f); line(p, 2.8f, 12, 5.2f, 12); line(p, 18.8f, 12, 21.2f, 12);
                line(p, 5.5f, 5.5f, 7.2f, 7.2f); line(p, 16.8f, 16.8f, 18.5f, 18.5f); line(p, 5.5f, 18.5f, 7.2f, 16.8f); line(p, 16.8f, 7.2f, 18.5f, 5.5f);
                break;
            case PLAY:
                p.moveTo(6.5f, 4); p.lineTo(6.5f, 20); p.lineTo(20, 12); p.close();
                break;
            case SLIDERS:
                line(p, 4, 7, 14, 7); line(p, 18, 7, 20, 7); line(p, 4, 17, 6, 17); line(p, 10, 17, 20, 17);
                p.addCircle(16, 7, 2.2f, Path.Direction.CW); p.addCircle(8, 17, 2.2f, Path.Direction.CW);
                break;
            case SAVE:
                p.moveTo(6, 4); p.lineTo(16, 4); p.lineTo(19, 7); p.lineTo(19, 19); p.quadTo(19, 20, 18, 20); p.lineTo(6, 20); p.quadTo(5, 20, 5, 19);
                p.lineTo(5, 5); p.quadTo(5, 4, 6, 4); p.close();
                p.moveTo(8, 4); p.lineTo(8, 9); p.lineTo(15, 9); p.lineTo(15, 4);
                p.moveTo(8, 20); p.lineTo(8, 14); p.lineTo(16, 14); p.lineTo(16, 20);
                break;
            default: break;
        }
        return p;
    }

    private static void line(Path p, float x0, float y0, float x1, float y1) { p.moveTo(x0, y0); p.lineTo(x1, y1); }

    private static final class Icon extends Drawable {
        final Path path;
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        Icon(Path path, int color, boolean fill) {
            this.path = path;
            paint.setColor(color);
            paint.setStyle(fill ? Paint.Style.FILL : Paint.Style.STROKE);
            paint.setStrokeWidth(1.9f);
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setStrokeJoin(Paint.Join.ROUND);
        }

        @Override public void draw(Canvas c) {
            Rect b = getBounds();
            float s = Math.min(b.width(), b.height()) / 24f;
            c.save();
            c.translate(b.left + (b.width() - 24 * s) / 2f, b.top + (b.height() - 24 * s) / 2f);
            c.scale(s, s);
            c.drawPath(path, paint);
            c.restore();
        }
        @Override public void setAlpha(int a) { paint.setAlpha(a); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
