package com.zettabridge.launcher;

import android.app.ActivityManager;
import android.app.Application;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;

import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Executor;

/**
 * Runs a plugin's own services inside the :guest process. The system only knows the launcher's
 * manifest, so a plugin's bindService and startService for its own service found nothing: Minecraft
 * PE's Microsoft sign-in talks to such a service (MsaSsoService) and gave up before it showed a
 * page.
 *
 * Only what an app does with services of its own is covered. The system does not know them: they
 * start with no other app, no alarm and no notification, and cannot be foreground services. Once
 * created, a service stays until the process ends, like the plugin's content providers.
 */
final class PluginServices {
    private static final String TAG = "zb-launcher";

    private static final class Running {
        Service service;
        IBinder binder;
        boolean bound;
        int startId;
    }

    private final LoadedPlugin plugin;
    private final Application host;
    /** Intent actions by service class, from the plugin's manifest. */
    private final Map<String, List<String>> actions;
    private final Handler main = new Handler(Looper.getMainLooper());
    /** Main thread only. */
    private final Map<String, Running> running = new HashMap<>();
    private final Map<ServiceConnection, String> connections = new IdentityHashMap<>();

    PluginServices(LoadedPlugin plugin, Application host) {
        this.plugin = plugin;
        this.host = host;
        this.actions = ManifestReader.serviceActions(plugin.resources, plugin.packageName);
    }

    /** The plugin service an intent names, by class or by an action within the app; or null. */
    private String resolve(Intent intent) {
        if (intent == null) return null;
        ComponentName component = intent.getComponent();
        String target = component != null ? component.getPackageName() : intent.getPackage();
        if (!plugin.packageName.equals(target) && !host.getPackageName().equals(target)) return null;
        if (component != null) {
            return plugin.services.containsKey(component.getClassName()) ? component.getClassName() : null;
        }
        for (Map.Entry<String, List<String>> service : actions.entrySet()) {
            if (service.getValue().contains(intent.getAction())) return service.getKey();
        }
        return null;
    }

    /** False when the intent is not for a plugin service. The connection hears back on executor, or the main thread. */
    boolean bind(Intent intent, ServiceConnection connection, Executor executor) {
        String name = resolve(intent);
        if (name == null || connection == null) return false;
        synchronized (connections) {
            connections.put(connection, name);
        }
        Intent copy = copy(intent);
        main.post(() -> {
            Running r = service(name);
            if (r == null) return;
            if (!r.bound) {
                r.bound = true;
                r.binder = r.service.onBind(copy);
            }
            Runnable connected = () -> {
                synchronized (connections) {
                    if (!name.equals(connections.get(connection))) return;  // unbound meanwhile
                }
                ComponentName component = new ComponentName(host, name);
                if (r.binder != null) connection.onServiceConnected(component, r.binder);
                else if (android.os.Build.VERSION.SDK_INT >= 28) connection.onNullBinding(component);
            };
            if (executor != null) executor.execute(connected);
            else connected.run();
        });
        return true;
    }

    /** False when the connection is not to a plugin service. */
    boolean unbind(ServiceConnection connection) {
        synchronized (connections) {
            return connections.remove(connection) != null;
        }
    }

    /** The started service, or null when the intent is not for a plugin service. */
    ComponentName start(Intent intent) {
        String name = resolve(intent);
        if (name == null) return null;
        Intent copy = copy(intent);
        main.post(() -> {
            Running r = service(name);
            if (r != null) r.service.onStartCommand(copy, 0, ++r.startId);
        });
        return new ComponentName(host, name);
    }

    boolean owns(Intent intent) {
        return resolve(intent) != null;
    }

    private Intent copy(Intent intent) {
        Intent copy = new Intent(intent);
        copy.setExtrasClassLoader(plugin.classLoader);
        return copy;
    }

    private Running service(String name) {
        Running r = running.get(name);
        if (r != null) return r;
        try {
            Service service = (Service) plugin.classLoader.loadClass(name).getDeclaredConstructor().newInstance();
            // The token is one the activity manager does not know, so it ignores stopSelf().
            Reflect.method(Service.class, "attach", Context.class, Class.forName("android.app.ActivityThread"),
                    String.class, IBinder.class, Application.class, Object.class)
                    .invoke(service, new PluginContext(host.getBaseContext(), plugin), null, name, new Binder(),
                            plugin.application, Reflect.method(ActivityManager.class, "getService").invoke(null));
            service.onCreate();
            r = new Running();
            r.service = service;
            running.put(name, r);
            Log.i(TAG, "plugin " + plugin.packageName + ": service " + name + " started");
            return r;
        } catch (ReflectiveOperationException | RuntimeException e) {
            Diagnostics.report(host, "plugin " + plugin.packageName + ": service " + name + " failed", e, false);
            return null;
        }
    }
}
