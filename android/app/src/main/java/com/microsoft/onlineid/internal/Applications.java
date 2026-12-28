package com.microsoft.onlineid.internal;

import android.content.Context;
import android.content.pm.PackageManager;

import com.zettabridge.launcher.PluginIdentity;

import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;

/**
 * Takes the place of the class of this name in the game (PluginClassLoader). The game's Microsoft
 * account library names the app that wants to sign in with it: package name and the hash of its
 * signing certificate. It asks Android for both and would get this launcher's, which Microsoft does
 * not know. The app that signs in is the game, so this names the game: its package, and the
 * certificate the bundled APK is really signed with.
 */
public class Applications {
    private static final String BASE32 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

    @SuppressWarnings("deprecation")
    public static String buildClientAppUri(Context context, String packageName) {
        String name = PluginIdentity.packageName();
        byte[] certificate = PluginIdentity.certificate();
        if (name == null || certificate == null) {
            // An unsigned game has no identity to give; the original's answer.
            name = packageName;
            try {
                certificate = context.getPackageManager().getPackageInfo(packageName, PackageManager.GET_SIGNATURES)
                        .signatures[0].toByteArray();
            } catch (PackageManager.NameNotFoundException e) {
                throw new IllegalStateException(e);
            }
        }
        try {
            return "android-app://" + name + "." + base32(MessageDigest.getInstance("SHA").digest(certificate));
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Of a SHA-1 hash: 20 bytes, so no incomplete group at the end. */
    private static String base32(byte[] bytes) {
        StringBuilder out = new StringBuilder(32);
        for (int i = 0; i < bytes.length; i += 5) {
            long group = 0;
            for (int j = 0; j < 5; j++) group = group << 8 | bytes[i + j] & 0xff;
            for (int shift = 35; shift >= 0; shift -= 5) out.append(BASE32.charAt((int) (group >>> shift) & 31));
        }
        return out.toString();
    }
}
