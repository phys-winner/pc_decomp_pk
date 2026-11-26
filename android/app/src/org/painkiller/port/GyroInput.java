package org.painkiller.port;

import android.content.Context;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.view.Display;
import android.view.Surface;
import android.view.View;

/** Relative aim from the phone sensor, independent of the touch and controller contacts. */
final class GyroInput implements SensorEventListener {
    private final View view;
    private final SensorManager sensors;
    private final Sensor gyro;
    private boolean listening;
    private int mode, rotation = -1;
    private float gain = 1;
    private long lastSample;

    GyroInput(View view) {
        this.view = view;
        sensors = (SensorManager) view.getContext().getSystemService(Context.SENSOR_SERVICE);
        gyro = sensors == null ? null : sensors.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
    }

    boolean available() { return gyro != null; }

    void update(boolean playing, int selectedMode, int sensitivity) {
        if (mode != selectedMode) lastSample = 0;
        mode = selectedMode;
        gain = sensitivity / 100f;
        boolean want = available() && playing && mode != 0;
        if (want && !listening) {
            lastSample = 0;
            listening = sensors.registerListener(this, gyro, SensorManager.SENSOR_DELAY_GAME);
        } else if (!want && listening) {
            sensors.unregisterListener(this);
            listening = false;
        }
    }

    @Override public void onSensorChanged(SensorEvent event) {
        if (!listening) return;
        long context = GameActivity.nativeTouchContext();
        int nextRotation = Surface.ROTATION_0;
        Display display = view.getDisplay();
        if (display != null) nextRotation = display.getRotation();
        if ((context & 3) != 2 || !enabled(mode, GameActivity.nativeAimState()) || rotation != nextRotation) {
            rotation = nextRotation;
            lastSample = 0;
            return;
        }
        long previous = lastSample;
        lastSample = event.timestamp;
        float seconds = (event.timestamp - previous) * 1e-9f;
        if (previous == 0 || seconds <= 0 || seconds > .1f) return;

        float pitch = event.values[0], yaw = event.values[1];
        switch (rotation) {
        case Surface.ROTATION_90: pitch = event.values[1]; yaw = -event.values[0]; break;
        case Surface.ROTATION_180: pitch = -event.values[0]; yaw = -event.values[1]; break;
        case Surface.ROTATION_270: pitch = -event.values[1]; yaw = event.values[0]; break;
        default: break;
        }
        float counts = GameControls.COUNTS_PER_DEGREE * gain;
        GameActivity.nativeGyro(delta(yaw, seconds) * counts, delta(pitch, seconds) * counts, context);
    }

    static boolean enabled(int mode, int aimState) {
        return mode == 4 || (mode & aimState) != 0;
    }

    static float delta(float radiansPerSecond, float seconds) {
        if (!Float.isFinite(radiansPerSecond)) return 0;
        float degreesPerSecond = (float) Math.toDegrees(radiansPerSecond);
        float magnitude = Math.max(0, Math.abs(degreesPerSecond) - .4f) * seconds;
        return Math.copySign(Math.min(25, magnitude), degreesPerSecond);
    }

    @Override public void onAccuracyChanged(Sensor sensor, int accuracy) { }
}
