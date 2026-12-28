package com.zettabridge.launcher;

import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.security.cert.Certificate;
import java.security.cert.CertificateEncodingException;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;

/**
 * Who the running plugin is: its package name and the certificate its APK is really signed with.
 * For a service on the internet that asks which app is calling. Everything on the phone goes by the
 * launcher's package, which is the one that is installed.
 */
public final class PluginIdentity {
    private static final String TAG = "zb-launcher";
    private static File read;
    private static byte[] certificate;

    private PluginIdentity() {}

    /** The plugin's package name, or null when none is loaded. */
    public static String packageName() {
        LoadedPlugin p = GuestRuntime.get().current();
        return p != null ? p.packageName : null;
    }

    /**
     * The certificate the plugin's APK is signed with (DER), or null when it is not signed. Java
     * checks the signature of the entry it is taken from.
     */
    public static synchronized byte[] certificate() {
        LoadedPlugin p = GuestRuntime.get().current();
        if (p == null || p.record == null) return null;
        File apk = p.record.apk();
        if (apk.equals(read)) return certificate;
        read = apk;
        certificate = null;
        try (JarFile jar = new JarFile(apk, true)) {
            JarEntry entry = jar.getJarEntry("AndroidManifest.xml");
            if (entry == null) return null;
            byte[] buffer = new byte[8192];
            try (InputStream in = jar.getInputStream(entry)) {
                while (in.read(buffer) >= 0) {
                    // Certificates are known once the whole entry has been read and checked.
                }
            }
            Certificate[] signers = entry.getCertificates();
            if (signers != null && signers.length > 0) certificate = signers[0].getEncoded();
        } catch (IOException | CertificateEncodingException | SecurityException e) {
            Log.w(TAG, "cannot read the signature of " + apk, e);
        }
        return certificate;
    }
}
