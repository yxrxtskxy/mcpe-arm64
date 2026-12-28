package com.zettabridge.launcher;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.util.Log;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.util.Locale;

/**
 * Private copies of the files OpenFileActivity was asked to open. The game gets a copy's URI in a
 * VIEW intent, as it would from another app, reads it, and tells what the file is from the end of
 * the URI. Not exported.
 */
public final class OpenedFileProvider extends ContentProvider {
    private static final String TAG = "mcpe-arm64";
    private static final String DIR = "opened-files";
    /** By then the game has long made the copy of its own that it imports from. */
    private static final long KEEP_MS = 60 * 60 * 1000;
    private static final int MAX_NAME = 80;

    /** Copies a file that another app lends us and returns the copy's URI. */
    static Uri store(Context c, Uri file, String name) throws IOException {
        // Never our own private files on another app's word.
        String own = c.getPackageName();
        if (file.getAuthority() != null && file.getAuthority().startsWith(own)) throw new IOException("our own file");
        if ("file".equals(file.getScheme())
                && new File(String.valueOf(file.getPath())).getCanonicalPath().startsWith(c.getDataDir().getCanonicalPath())) {
            throw new IOException("our own file");
        }
        File dir = new File(c.getCacheDir(), DIR);
        File[] old = dir.listFiles();
        if (old != null) {
            for (File f : old) {
                if (System.currentTimeMillis() - f.lastModified() > KEEP_MS && !f.delete()) Log.w(TAG, "cannot delete " + f);
            }
        }
        File copy = new File(dir, plain(name));
        try (InputStream in = c.getContentResolver().openInputStream(file)) {
            if (in == null) throw new IOException("no data behind " + file);
            PluginFiles.copyAtomic(in, copy);
        }
        return new Uri.Builder().scheme("content").authority(own + ".openedfile").appendPath(copy.getName()).build();
    }

    /** Whether a URI is one of ours, with its file still there. */
    static boolean isStored(Context c, Uri uri) {
        return uri != null && (c.getPackageName() + ".openedfile").equals(uri.getAuthority()) && file(c, uri) != null;
    }

    /** The game splits what it is told at every '&', and shows the name inside the file anyway. */
    private static String plain(String name) {
        int dot = name.lastIndexOf('.');
        String base = name.substring(0, dot).replaceAll("[^A-Za-z0-9 _-]", "_");
        if (base.length() > MAX_NAME) base = base.substring(0, MAX_NAME);
        return base + name.substring(dot).toLowerCase(Locale.ROOT);
    }

    /** The copy a URI names, or null: only a plain file name directly inside DIR. */
    private static File file(Context c, Uri uri) {
        String name = uri.getLastPathSegment();
        if (uri.getPathSegments().size() != 1 || name.startsWith(".") || name.contains("/")) return null;
        File file = new File(new File(c.getCacheDir(), DIR), name);
        return file.isFile() ? file : null;
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        File file = file(getContext(), uri);
        if (file == null) throw new FileNotFoundException(uri.toString());
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public String getType(Uri uri) {
        return "application/octet-stream";
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        return 0;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        return 0;
    }
}
