package com.zettabridge.launcher;

import android.app.Activity;
import android.graphics.Rect;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;
import android.view.ViewTreeObserver;
import android.view.WindowInsets;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.PopupWindow;

import java.lang.reflect.Field;

/**
 * Opens the soft keyboard for Minecraft PE's hidden text box when the game's own attempt fails.
 *
 * The game types into an EditText in a popup window placed far off screen. 200 ms after showing the
 * popup it sends the box one made-up tap, which is what asks for the keyboard. Android ignores that
 * request when the box is not laid out or its window has no focus yet, as on a slower or busier
 * phone, and the game never asks again. This asks until the keyboard is there. A popup that gets no
 * focus at all off screen is moved to the screen's corner, one pixel large.
 *
 * The box was made for a finger. While a mouse is there, clicks beside it are handled for it as well
 * (letClicksThrough).
 */
final class HiddenTextInput implements ViewTreeObserver.OnGlobalLayoutListener, Runnable {
    private static final String TAG = "zb-launcher";
    private static final String POPUP_FIELD = "mHiddenTextInputDialog";
    private static final String BOX_FIELD = "textInputWidget";

    /** After the game's own attempt, so that a phone where it works sees no difference. */
    private static final long FIRST_CHECK_MS = 350;
    private static final long RETRY_MS = 150;
    private static final int MAX_CHECKS = 20;
    /** Checks without window focus before the popup is moved onto the screen. */
    private static final int UNFOCUSED_CHECKS = 3;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Activity activity;
    private final Field popupField;
    private final Field boxField;
    private PopupWindow handled;
    private int checks;
    private boolean moved;

    private HiddenTextInput(Activity activity, Field popupField, Field boxField) {
        this.activity = activity;
        this.popupField = popupField;
        this.boxField = boxField;
    }

    /** Does nothing for an activity that is not the game's. */
    static void attach(Activity activity) {
        try {
            Field popup = activity.getClass().getDeclaredField(POPUP_FIELD);
            Field box = activity.getClass().getDeclaredField(BOX_FIELD);
            if (!PopupWindow.class.isAssignableFrom(popup.getType()) || !EditText.class.isAssignableFrom(box.getType())) return;
            popup.setAccessible(true);
            box.setAccessible(true);
            HiddenTextInput input = new HiddenTextInput(activity, popup, box);
            // Showing the popup replaces the activity's content view, so it always ends in a layout.
            activity.getWindow().getDecorView().getViewTreeObserver().addOnGlobalLayoutListener(input);
        } catch (NoSuchFieldException ignored) {
            // Another app, or another version of the game.
        }
    }

    @Override
    public void onGlobalLayout() {
        PopupWindow popup = popup();
        if (popup == handled) return;
        handled = popup;
        handler.removeCallbacks(this);
        if (popup == null) return;
        checks = 0;
        moved = false;
        handler.postDelayed(this, FIRST_CHECK_MS);
        if (MouseCapture.mouseConnected()) letClicksThrough(popup);
    }

    /**
     * The popup takes every touch and click on the screen and goes back at the first. That suits a
     * finger, which first closes the keyboard; with a mouse the game closes the whole chat, and what
     * was typed is lost. The keys stay with the popup, clicks go where they point.
     */
    private static void letClicksThrough(PopupWindow popup) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) return;
        popup.setTouchModal(false);
        popup.setOutsideTouchable(false);
        popup.update();
    }

    @Override
    public void run() {
        PopupWindow popup = popup();
        EditText box = (EditText) get(boxField);
        if (popup == null || popup != handled || !popup.isShowing() || box == null) return;
        if (keyboardIsOpen()) {
            if (checks > 0) Log.i(TAG, "text input: keyboard opened after " + checks + " more request(s)");
            return;
        }
        if (++checks > MAX_CHECKS) {
            Log.w(TAG, "text input: the keyboard does not open; window focus " + box.hasWindowFocus());
            return;
        }
        if (box.hasWindowFocus()) {
            box.requestFocus();
            InputMethodManager imm = activity.getSystemService(InputMethodManager.class);
            if (imm != null) imm.showSoftInput(box, 0);
        } else if (checks >= UNFOCUSED_CHECKS && !moved) {
            moved = true;
            Log.i(TAG, "text input: no focus off screen, moving the text box onto the screen");
            popup.update(0, 0, 1, 1);
        }
        handler.postDelayed(this, RETRY_MS);
    }

    private PopupWindow popup() {
        return (PopupWindow) get(popupField);
    }

    private Object get(Field field) {
        try {
            return field.get(activity);
        } catch (IllegalAccessException e) {
            return null;
        }
    }

    private boolean keyboardIsOpen() {
        View decor = activity.getWindow().getDecorView();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            WindowInsets insets = decor.getRootWindowInsets();
            if (insets != null && insets.isVisible(WindowInsets.Type.ime())) return true;
        }
        // Before Android 11 only by what it covers, which is also how the game measures it.
        Rect visible = new Rect();
        decor.getWindowVisibleDisplayFrame(visible);
        return decor.getHeight() - visible.height() > decor.getHeight() / 6;
    }
}
