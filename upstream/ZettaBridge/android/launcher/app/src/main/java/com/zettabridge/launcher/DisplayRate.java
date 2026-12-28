package com.zettabridge.launcher;

import android.app.Activity;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;

import com.zettabridge.core.ZBridge;

/**
 * Tells the translator how often the display refreshes, now and after every change (a phone may
 * move between 60 and 165 Hz while a game runs). Its frame clock moves a patched game's time by
 * whole refreshes (core/include/zb/frame_clock.h).
 */
final class DisplayRate implements DisplayManager.DisplayListener {
    private static DisplayRate instance;

    private final Display display;

    private DisplayRate(Display display) {
        this.display = display;
    }

    /** Main thread. The first activity's display is followed for the life of the process. */
    @SuppressWarnings("deprecation")  // Activity.getDisplay() needs API 30
    static void follow(Activity activity) {
        if (instance != null) return;
        Display display = activity.getWindowManager().getDefaultDisplay();
        DisplayManager manager = activity.getSystemService(DisplayManager.class);
        if (display == null || manager == null) return;
        instance = new DisplayRate(display);
        manager.registerDisplayListener(instance, new Handler(Looper.getMainLooper()));
        instance.report();
    }

    private void report() {
        ZBridge.setDisplayRefreshRate(display.getRefreshRate());
    }

    @Override
    public void onDisplayAdded(int displayId) {}

    @Override
    public void onDisplayRemoved(int displayId) {}

    @Override
    public void onDisplayChanged(int displayId) {
        if (displayId == display.getDisplayId()) report();
    }
}
