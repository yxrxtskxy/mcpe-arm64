package com.zettabridge.launcher;

import android.app.Activity;
import android.app.NativeActivity;
import android.hardware.input.InputManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.InputDevice;
import android.view.View;
import android.view.ViewTreeObserver;

import com.zettabridge.core.ZBridge;

import java.util.HashSet;
import java.util.Set;

/**
 * Captures the mouse pointer while the game holds it to look around: the pointer disappears, stops
 * at no edge of the screen, and its events carry movement (core/include/zb/mouse_input.h). Android
 * ends a capture when the window loses its focus, and takes a request only while it has it.
 */
final class MouseCapture
        implements ZBridge.PointerListener, InputManager.InputDeviceListener, ViewTreeObserver.OnWindowFocusChangeListener {
    private static final String TAG = "zb-launcher";
    private static final long CHECK_MS = 300;
    private static final int MAX_CHECKS = 10;

    private static MouseCapture instance;

    private final Handler handler = new Handler(Looper.getMainLooper());
    /** Descriptors of touchpads, which Android 13 and older report as a mouse until captured. */
    private final Set<String> touchpads = new HashSet<>();
    private volatile boolean grabbed;
    private Activity game;
    private boolean requested;
    private final Runnable check = this::check;
    private int checks;

    /** Main thread, for each of the plugin's activities; only the game itself has a use for it. */
    static void attach(Activity activity) {
        if (!(activity instanceof NativeActivity)) return;
        if (instance == null) {
            instance = new MouseCapture();
            ZBridge.setPointerListener(instance);
            InputManager devices = activity.getSystemService(InputManager.class);
            if (devices != null) devices.registerInputDeviceListener(instance, instance.handler);
        }
        instance.game = activity;
        activity.getWindow().getDecorView().getViewTreeObserver().addOnWindowFocusChangeListener(instance);
    }

    /** Anything that moves the pointer, a touchpad too. */
    static boolean mouseConnected() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device != null && (device.supportsSource(InputDevice.SOURCE_MOUSE)
                    || device.supportsSource(InputDevice.SOURCE_MOUSE_RELATIVE)
                    || device.supportsSource(InputDevice.SOURCE_TOUCHPAD))) {
                return true;
            }
        }
        return false;
    }

    @Override
    public void onPointerGrabbed(boolean grabbed) {
        this.grabbed = grabbed;
        handler.post(this::update);
    }

    /**
     * Asks for what the game wants now, whether or not it is so already: the answer comes later, and
     * View.hasPointerCapture() may still say what was asked for before. Android ignores repetitions.
     * Before Android 13 it ignores a release this early, too; the mouse changes when the capture
     * starts, and that comes back here.
     */
    private void update() {
        View decor = game.getWindow().getDecorView();
        handler.removeCallbacks(check);
        if (grabbed && hasMouse()) {
            if (!decor.hasWindowFocus()) return;  // onWindowFocusChanged
            requested = true;
            checks = 0;
            decor.requestPointerCapture();
            handler.postDelayed(check, CHECK_MS);
        } else if (requested || decor.hasPointerCapture()) {
            requested = false;
            decor.releasePointerCapture();
        }
    }

    /**
     * Android refuses a request without an answer, for one because its input service does not know yet
     * that the window has the focus. Without the capture the pointer stays, and stops at the edges.
     */
    private void check() {
        View decor = game.getWindow().getDecorView();
        if (decor.hasPointerCapture()) {
            Log.i(TAG, "mouse: pointer captured" + (checks > 0 ? " after " + checks + " more request(s)" : ""));
            return;
        }
        if (!decor.hasWindowFocus()) return;  // onWindowFocusChanged
        if (++checks > MAX_CHECKS) {
            Log.w(TAG, "mouse: Android does not let the pointer be captured");
            return;
        }
        decor.requestPointerCapture();
        handler.postDelayed(check, CHECK_MS);
    }

    /** Not a touchpad: captured, it reports fingers, which the game cannot use. */
    private boolean hasMouse() {
        boolean mouse = false;
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device == null) continue;
            if (device.supportsSource(InputDevice.SOURCE_TOUCHPAD)) {
                touchpads.add(device.getDescriptor());
            } else if (device.supportsSource(InputDevice.SOURCE_MOUSE)
                    || device.supportsSource(InputDevice.SOURCE_MOUSE_RELATIVE)) {  // while captured
                mouse |= !touchpads.contains(device.getDescriptor());
            }
        }
        return mouse;
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        if (hasFocus) handler.post(this::update);
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        update();
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        if (!hasMouse()) ZBridge.releaseMouseButtons();
        update();
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
        update();
        // Android 12 may say this before it says that the capture has started.
        if (Build.VERSION.SDK_INT == Build.VERSION_CODES.S || Build.VERSION.SDK_INT == Build.VERSION_CODES.S_V2) {
            handler.postDelayed(this::update, 200);
        }
    }
}
