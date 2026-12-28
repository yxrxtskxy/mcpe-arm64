package com.zettabridge.launcher;

import android.app.PendingIntent;
import android.os.Build;
import android.util.Log;

import java.util.Collections;
import java.util.Set;

/**
 * Android changes some behavior by an app's targetSdk, and a plugin runs under the launcher's. Code
 * from before Android 12 creates a PendingIntent without saying whether it is mutable, which throws
 * for an app that targets Android 12. This turns that rule off in the :guest process, as Android
 * itself does for an app of the plugin's age.
 */
final class OldAppBehavior {
    private static final String TAG = "zb-launcher";
    private static boolean applied;

    private OldAppBehavior() {}

    static synchronized void apply(int targetSdk) {
        if (applied || targetSdk >= Build.VERSION_CODES.S || Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return;
        applied = true;
        try {
            long change = Reflect.field(PendingIntent.class, "PENDING_INTENT_EXPLICIT_MUTABILITY_REQUIRED").getLong(null);
            Class<?> compatibility = Class.forName("android.compat.Compatibility");
            Class<?> config = Class.forName("android.compat.Compatibility$ChangeConfig");
            Object off = config.getConstructor(Set.class, Set.class)
                    .newInstance(Collections.<Long>emptySet(), Collections.singleton(change));
            Reflect.method(compatibility, "setOverrides", config).invoke(null, off);
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.w(TAG, "old PendingIntent rules unavailable: " + e);
        }
    }
}
