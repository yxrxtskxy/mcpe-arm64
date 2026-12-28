package com.zettabridge.launcher;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.Log;
import android.view.Gravity;
import android.widget.FrameLayout;
import android.widget.ProgressBar;
import android.widget.Toast;

import java.io.IOException;
import java.util.Locale;

/**
 * Opens a world, pack, add-on or world template from another app (a file manager, a browser, a
 * chat) in the game. The other app lends its file to this activity only, so it is copied
 * (OpenedFileProvider) before the game starts, or comes back to the front, and imports the copy.
 */
public class OpenFileActivity extends Activity {
    private static final String TAG = "mcpe-arm64";
    /** What the game imports, by file name (libminecraftpe.so, nativeProcessIntentUriQuery). */
    private static final String[] EXTENSIONS = {".mcworld", ".mcpack", ".mcaddon", ".mctemplate"};

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        Uri file = getIntent().getData();
        if (state != null || file == null) {  // recreated: the first instance's copy goes on
            finish();
            return;
        }
        FrameLayout root = new FrameLayout(this);
        root.addView(new ProgressBar(this), new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        setContentView(root);
        // A world can be large, and its provider may have to download it first.
        new Thread(() -> open(file), "mcpe-open-file").start();
    }

    private void open(Uri file) {
        String name = null;
        Uri copy = null;
        String problem = null;
        try {
            name = name(file);
            if (name == null) {
                problem = "This is not a Minecraft world or pack";
            } else {
                copy = OpenedFileProvider.store(this, file, name);
            }
        } catch (IOException | RuntimeException e) {  // providers throw what they like
            Log.w(TAG, "cannot open " + file, e);
            problem = "Cannot read " + (name != null ? name : "the file");
        }
        final Uri opened = copy;
        final String message = problem;
        runOnUiThread(() -> {
            if (opened != null) {
                startActivity(GameLauncherActivity.openIntent(this, opened));
            } else {
                Toast.makeText(this, message, Toast.LENGTH_LONG).show();
            }
            finish();
        });
    }

    /** The file's name when it is one the game imports, or null. */
    private String name(Uri file) {
        String shown = null;
        if ("content".equals(file.getScheme())) {
            try (Cursor c = getContentResolver().query(file, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                if (c != null && c.moveToFirst()) shown = c.getString(0);
            }
        }
        if (isGameFile(shown)) return shown;
        String last = file.getLastPathSegment();  // for a file name in the URI only, path and all
        return isGameFile(last) ? last.substring(last.lastIndexOf('/') + 1) : null;
    }

    private static boolean isGameFile(String name) {
        if (name == null) return false;
        for (String extension : EXTENSIONS) {
            if (name.toLowerCase(Locale.ROOT).endsWith(extension)) return true;
        }
        return false;
    }
}
