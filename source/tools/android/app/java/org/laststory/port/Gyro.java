package org.laststory.port;

import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.view.Surface;

/**
 * Aiming by moving the device (the user, 30 Dec 2026: only while the crosshair is there). This only says how far the device was turned; whether
 * there is a crosshair the game's side knows (gyro.cpp), and only then something moves. The sensor runs while the setting is on and the game is in front.
 */
final class Gyro implements SensorEventListener {
    private final GameActivity a;
    private SensorManager m;
    private Sensor turn, down;                          // (asked for at the first look: the activity is not whole before)
    private HandlerThread thread;
    private long before;
    private final float[] up = {0, 0, 0};                // where up is, in the device's own axes; length 1, or 0: not known yet
    private volatile int rotation;                      // the screen's
    private volatile float side = 1, tilt = 1;          // how far, and below 0: the other way round
    private final float[] off = {0, 0, 0};              // the sensor's own error, radians a second
    private float still;                                // for how long, in seconds
    private static float hold(float v) { return Math.max(-0.03f, Math.min(0.03f, v)); }
    private int looks, turns;
    private float left, tilted;                         // (for the log)
    /** A script's test that looks at the sensor. */
    static boolean TELL() { return android.system.Os.getenv("TLS_GYROLOG") != null; }

    Gyro(GameActivity a) { this.a = a; }
    private void look() {
        if (m != null) return;
        m = a.getSystemService(SensorManager.class);
        if (m == null) return;
        turn = m.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        down = m.getDefaultSensor(Sensor.TYPE_GRAVITY);
    }
    boolean there() { look(); return turn != null; }

    /** On the main thread, as often as wanted. */
    void run(boolean on) { run(on, side, tilt); }
    void run(boolean on, float side, float tilt) {
        this.side = side; this.tilt = tilt;
        if (!on && thread == null) return;
        look();
        rotation = a.getWindowManager().getDefaultDisplay().getRotation();
        if (on == (thread != null) || turn == null) return;
        if (on) {
            before = 0;
            thread = new HandlerThread("gyroscope");
            thread.start();
            Handler h = new Handler(thread.getLooper());
            m.registerListener(this, turn, 5000, h);     // 200 a second, the most without a permission
            if (down != null) m.registerListener(this, down, 20000, h);
        } else {
            m.unregisterListener(this);
            thread.quitSafely();
            thread = null;
        }
        Log.i("laststory", "gyroscope: " + (on ? "on, " + turn.getName() : "off"));
    }

    @Override public void onAccuracyChanged(Sensor s, int accuracy) {}
    @Override public void onSensorChanged(SensorEvent e) {
        float x = e.values[0], y = e.values[1], z = e.values[2];
        if (e.sensor.getType() == Sensor.TYPE_GRAVITY) {
            float l = (float) Math.sqrt(x * x + y * y + z * z);
            if (++looks % 25 == 0) rotation = a.getWindowManager().getDefaultDisplay().getRotation();        // twice a second: turned round by half, the app is not told
            if (l > 1) { up[0] = x / l; up[1] = y / l; up[2] = z / l; }
            return;
        }
        final float dt = (e.timestamp - before) / 1e9f;
        before = e.timestamp;
        if (dt <= 0 || dt > 0.1f) return;                // the first one, or after a pause
        // What the sensor says while the device lies still is its own error (the Pocket 6's: about 5 degrees a minute), learned within a second or two and
        // taken off, or the crosshair would creep. Still: for half a second hardly any turning (under 0.7 degrees a second). Below a tenth of that nothing moves.
        final float dx = x - off[0], dy = y - off[1], dz = z - off[2], turning = dx * dx + dy * dy + dz * dz;
        still = turning < 0.012f * 0.012f ? still + dt : 0;
        if (still > 0.5f) { off[0] = hold(off[0] + dx * 0.01f); off[1] = hold(off[1] + dy * 0.01f); off[2] = hold(off[2] + dz * 0.01f); }
        if (++turns % 200 == 0 && TELL()) Log.i("laststory", "gyroscope: turned " + left + " to the left, " + tilted + " up; up is " + up[0] + " " + up[1] + " " + up[2] + "; own error " + off[0] + " " + off[1] + " " + off[2] + ", screen " + rotation);
        if (still > 0.5f && turning < 0.004f * 0.004f) return;
        x = dx; y = dy; z = dz;
        // up and down: around the screen's own line from left to right
        float pitch;
        switch (rotation) {
            case Surface.ROTATION_90: pitch = -y; break;
            case Surface.ROTATION_180: pitch = -x; break;
            case Surface.ROTATION_270: pitch = y; break;
            default: pitch = x;
        }
        // left and right: around the room's vertical line, however far the device is leaned back; without that sensor, around the screen's own
        float yaw;
        if (up[0] != 0 || up[1] != 0 || up[2] != 0) yaw = x * up[0] + y * up[1] + z * up[2];
        else switch (rotation) {
            case Surface.ROTATION_90: yaw = x; break;
            case Surface.ROTATION_180: yaw = -y; break;
            case Surface.ROTATION_270: yaw = -x; break;
            default: yaw = y;
        }
        left += yaw * dt; tilted += pitch * dt;
        GameActivity.turned(yaw * dt * side, pitch * dt * tilt);
    }
}
