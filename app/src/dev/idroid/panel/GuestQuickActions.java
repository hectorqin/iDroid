// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.app.Dialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.ConnectivityManager;
import android.net.NetworkCapabilities;
import android.os.Build;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.Button;
import android.widget.ScrollView;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;

/** Guest actions shared by the settings entry and the optional panel button. */
final class GuestQuickActions {
    static final String ACTION = "dev.idroid.panel.GUEST_QUICK_ACTIONS";
    private final MainActivity activity;
    private final PanelView panel;
    private final Ui ui;
    private final SharedPreferences prefs;
    private final SharedPreferences.OnSharedPreferenceChangeListener changed = (p, key) -> {
        if (QuickButton.ENABLED.equals(key)) updateButton();
    };
    private QuickButton floating;
    private boolean active;
    private Dialog dialog;
    private boolean restarting;

    GuestQuickActions(MainActivity activity, PanelView panel) {
        this.panel = panel;
        this.activity = activity;
        ui = new Ui(activity);
        prefs = activity.getSharedPreferences("panel", Context.MODE_PRIVATE);
    }

    void setActive(boolean active) {
        this.active = active;
        if (active) prefs.registerOnSharedPreferenceChangeListener(changed);
        else {
            prefs.unregisterOnSharedPreferenceChangeListener(changed);
            close();
        }
        updateButton();
    }

    private void updateButton() {
        boolean show = active && !restarting && dialog == null && prefs.getBoolean(QuickButton.ENABLED, false);
        if (show && floating == null) {
            floating = new QuickButton(activity, prefs, this::show, panel::home);
            floating.attach(activity.findViewById(android.R.id.content));
        }
        if (floating != null) floating.setVisibility(show ? View.VISIBLE : View.GONE);
    }

    private void close() {
        if (dialog != null) dialog.dismiss();
        dialog = null;
    }

    private int dp(int size) {
        return ui.dp(size);
    }

    private LinearLayout row(LinearLayout parent) {
        LinearLayout row = new LinearLayout(activity);
        row.setBaselineAligned(false);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT);
        lp.topMargin = dp(6);
        parent.addView(row, lp);
        return row;
    }

    // One focus target per tile. Let translated labels wrap and both cells grow to the taller one.
    private Button tile(LinearLayout row, int label, int icon, int tint, Runnable action) {
        Button button = new Button(activity);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextColor(tint == R.color.quick_restart ? activity.getColor(tint) : ui.textPrimary);
        button.setTextSize(icon == 0 ? 14 : 13);
        button.setGravity(Gravity.CENTER);
        button.setMinimumWidth(0);
        button.setMinWidth(0);
        button.setMinHeight(dp(icon == 0 ? 48 : 64));
        button.setStateListAnimator(null);
        if (icon != 0) {
            Drawable image = activity.getDrawable(icon).mutate();
            image.setTint(activity.getColor(tint));
            image.setBounds(0, 0, dp(21), dp(21));
            button.setCompoundDrawables(null, image, null, null);
            button.setCompoundDrawablePadding(dp(4));
        }
        GradientDrawable background = new GradientDrawable();
        background.setColor(activity.getColor(icon == 0 && label == R.string.nav_restart
                ? R.color.quick_confirm : R.color.quick_tile));
        background.setCornerRadius(dp(14));
        button.setBackground(new RippleDrawable(ColorStateList.valueOf(activity.getColor(R.color.quick_ripple)),
                background, null));
        button.setPadding(dp(4), dp(8), dp(4), dp(8));
        button.setOnClickListener(v -> {
            close();
            if (action != null) action.run();
        });
        LinearLayout.LayoutParams cell = new LinearLayout.LayoutParams(0, MATCH_PARENT, 1);
        if (row.getChildCount() != 0) cell.setMarginStart(dp(6));
        row.addView(button, cell);
        return button;
    }

    private LinearLayout sheet(int title) {
        dialog = new Dialog(activity, R.style.Idroid_Dialog);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(12), dp(14), dp(12), dp(12));
        TextView heading = ui.label(box, activity.getText(title), 16, ui.textPrimary);
        heading.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        heading.setPadding(dp(6), 0, dp(6), dp(4));
        if (Build.VERSION.SDK_INT >= 28) heading.setAccessibilityHeading(true);
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(box);
        dialog.setContentView(scroll);
        dialog.setCanceledOnTouchOutside(true);
        Window w = dialog.getWindow();
        w.setBackgroundDrawable(ui.sheet(dp(24)));
        if (Build.VERSION.SDK_INT >= 31) w.setBackgroundBlurRadius(dp(20));
        int width = Math.min(dp(292), panel.getWidth() - dp(24));
        w.setLayout(width > 0 ? width : dp(292), WRAP_CONTENT);
        return box;
    }

    private void present(Runnable cleanup) {
        dialog.setOnDismissListener(d -> {
            if (cleanup != null) cleanup.run();
            if (d == dialog) dialog = null;
            updateButton();
        });
        dialog.show();
        updateButton();
    }

    private void unavailable() {
        Toast.makeText(activity, R.string.nav_unavailable, Toast.LENGTH_SHORT).show();
    }

    private void guest(char command) {
        if (!Installer.quickAction(activity, (byte)command)) unavailable();
    }

    private String network() {
        ConnectivityManager cm = activity.getSystemService(ConnectivityManager.class);
        NetworkCapabilities n = cm == null ? null : cm.getNetworkCapabilities(cm.getActiveNetwork());
        if (n == null) return activity.getString(R.string.nav_offline);
        String transport = n.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ? "Wi-Fi"
                : n.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) ? activity.getString(R.string.nav_mobile)
                : n.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) ? activity.getString(R.string.nav_ethernet) : activity.getString(R.string.nav_network);
        if (n.hasTransport(NetworkCapabilities.TRANSPORT_VPN)) transport += " · VPN";
        return transport + " · " + activity.getString(n.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
                ? R.string.nav_online : R.string.nav_limited);
    }

    void show() {
        if (!active || restarting || (dialog != null && dialog.isShowing())) return;
        LinearLayout box = sheet(R.string.nav_title);
        LinearLayout first = row(box);
        tile(first, R.string.nav_back, R.drawable.ic_tray_back, R.color.quick_navigation, () -> {
            if (panel.backStart(0, panel.getHeight() / 2f)) panel.backEnd(true);
        });
        tile(first, R.string.nav_home, R.drawable.action_home, R.color.quick_navigation, panel::home);
        LinearLayout second = row(box);
        tile(second, R.string.nav_switcher, R.drawable.ic_tray_switcher, R.color.quick_navigation, panel::appSwitcher);
        tile(second, R.string.nav_switch, R.drawable.nav_switch, R.color.quick_icon,
                () -> activity.startActivity(new Intent(activity, SettingsActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)));

        View divider = new View(activity);
        divider.setBackgroundColor(activity.getColor(R.color.glass_line));
        LinearLayout.LayoutParams rule = new LinearLayout.LayoutParams(MATCH_PARENT, dp(1));
        rule.setMargins(dp(4), dp(12), dp(4), dp(6));
        box.addView(divider, rule);
        LinearLayout centers = row(box);
        Button control = tile(centers, R.string.nav_control, R.drawable.nav_control, R.color.quick_icon,
                () -> guest('C'));
        // Keep the original hold shortcut as well as the now visible single-tap action.
        control.setContentDescription(activity.getString(R.string.nav_control_hint));
        control.setOnLongClickListener(v -> { close(); guest('N'); return true; });
        tile(centers, R.string.nav_notifications, R.drawable.action_notifications, R.color.quick_icon,
                () -> guest('N'));
        LinearLayout settings = row(box);
        tile(settings, R.string.nav_wifi, R.drawable.nav_wifi, R.color.quick_icon, () -> guest('W'));
        tile(settings, R.string.nav_location, R.drawable.nav_location, R.color.quick_icon, () -> guest('L'));
        LinearLayout last = row(box);
        tile(last, R.string.nav_enable_assist, R.drawable.nav_assist, R.color.quick_icon, () -> guest('E'));
        tile(last, R.string.nav_restart, R.drawable.nav_restart, R.color.quick_restart, this::confirmRestart);

        TextView net = ui.label(box, "", 12, activity.getColor(R.color.quick_icon));
        net.setPadding(dp(6), dp(10), dp(6), 0);
        Runnable refresh = new Runnable() {
            public void run() {
                net.setText("Android · " + network());
                net.postDelayed(this, 2000);
            }
        };
        present(() -> net.removeCallbacks(refresh));
        refresh.run();
    }

    private void confirmRestart() {
        LinearLayout box = sheet(R.string.nav_confirm_restart);
        TextView detail = ui.label(box, activity.getText(R.string.nav_restart_detail), 14, activity.getColor(R.color.quick_icon));
        detail.setPadding(dp(6), dp(8), dp(6), dp(12));
        LinearLayout buttons = row(box);
        Button cancel = tile(buttons, android.R.string.cancel, 0, R.color.text_primary, null);
        tile(buttons, R.string.nav_restart, 0, R.color.text_primary, this::restart);
        present(null);
        cancel.requestFocus();
    }

    private void restart() {
        if (restarting) return;
        restarting = true;
        updateButton();
        Context app = activity.getApplicationContext();
        new Thread(() -> {
            Kernel.restartPhone(app);
            activity.runOnUiThread(() -> {
                if (!activity.isFinishing() && !activity.isDestroyed()) activity.recreate();
            });
        }, "restart guest").start();
    }
}
