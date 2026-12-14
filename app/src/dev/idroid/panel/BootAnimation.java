// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;

/**
 * What the panel shows while iOS is not there yet: iOSoSD's logo (the chip and the orange,
 * drawable-nodpi/iososd_logo.png, also the app's icon), which fades and grows in, then
 * glows and dims a little while it waits.
 *
 * The picture is a function of the time alone and is drawn in its own units: it is WIDTH
 * wide, its middle at x = 0, y grows downwards, from TOP to BOTTOM.
 */
final class BootAnimation {
    /** Seconds after which the logo is in; from then on it only idles. */
    static final float INTRO = 1.2f;
    /** The picture's width and how far it reaches above and below the origin. */
    static final float WIDTH = 232, TOP = -150, BOTTOM = 74;

    private static final float SIZE = BOTTOM - TOP;  // the logo is square
    private static final float IN = 0.8f;            // seconds to fade and grow in
    private static final float BREATH = 2.8f;        // seconds of one glow and dim
    private static final float TAU = (float) (2 * Math.PI);

    private final Bitmap logo;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final RectF where = new RectF();

    BootAnimation(Context context) {
        logo = BitmapFactory.decodeResource(context.getResources(), R.drawable.iososd_logo);
    }

    /** Draws the picture at `t` seconds, its origin at (cx, cy), `unit` pixels to a unit. */
    void draw(Canvas c, float cx, float cy, float unit, float t) {
        if (logo == null) return;
        float in = t >= IN ? 1 : 1 - (1 - t / IN) * (1 - t / IN) * (1 - t / IN);  // cubic out
        float breath = t < INTRO ? 0 : 0.5f - 0.5f * (float) Math.cos(TAU * (t - INTRO) / BREATH);
        float half = SIZE / 2 * unit * (0.92f + 0.08f * in);
        float mid = cy + (TOP + BOTTOM) / 2 * unit;
        where.set(cx - half, mid - half, cx + half, mid + half);
        paint.setAlpha((int) (255 * in * (1 - 0.22f * breath)));
        c.drawBitmap(logo, null, where, paint);
    }
}
