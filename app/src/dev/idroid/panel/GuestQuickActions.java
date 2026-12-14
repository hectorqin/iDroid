// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.app.Dialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.ConnectivityManager;
import android.net.NetworkCapabilities;
import android.os.Build;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.Button;
import android.widget.GridLayout;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;

/** Guest actions shared by the settings entry and the optional panel button. */
final class GuestQuickActions {
    static final String ACTION = "dev.idroid.panel.GUEST_QUICK_ACTIONS";
    private final MainActivity activity;
    private final PanelView panel;
    private final Device device;
    private final Ui ui;
    private final SharedPreferences prefs;
    private final SharedPreferences.OnSharedPreferenceChangeListener changed = (p, key) -> {
        if (QuickButton.ENABLED.equals(key)) updateButton();
    };
    private QuickButton floating;
    private boolean active;
    private Dialog dialog;
    private boolean changingPower;

    GuestQuickActions(MainActivity activity, PanelView panel, Device device) {
        this.panel = panel;
        this.activity = activity;
        this.device = device;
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
        boolean show = active && !changingPower && dialog == null && prefs.getBoolean(QuickButton.ENABLED, false);
        if (show && floating == null) {
            floating = new QuickButton(activity, prefs, this::show, device == Device.PHONE ? panel::home : null);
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

    // A delayed click (or a second finger) must not dismiss a newer dialog or confirm it.
    private void select(Dialog owner, Runnable action) {
        if (!active || changingPower || Device.current(activity) != device
                || owner != dialog || !owner.isShowing()) return;
        close();
        if (action != null) action.run();
    }

    private RippleDrawable background(int tint) {
        int fill = tint == R.color.quick_navigation ? R.color.quick_navigation_tile
                : tint == R.color.quick_restart ? R.color.quick_restart_tile
                : tint == R.color.quick_shutdown ? R.color.quick_shutdown_tile : R.color.quick_tile;
        GradientDrawable tile = new GradientDrawable();
        tile.setColor(activity.getColor(fill));
        tile.setCornerRadius(dp(16));
        tile.setStroke(Math.max(1, dp(1)), (activity.getColor(tint) & 0x00ffffff)
                | (fill == R.color.quick_tile ? 0x0f000000 : 0x26000000));
        return new RippleDrawable(ColorStateList.valueOf(activity.getColor(R.color.quick_ripple)), tile, null);
    }

    private int sheetWidth() {
        int available = panel.getWidth() - dp(24);
        return available > 0 ? Math.min(dp(328), available) : dp(328);
    }

    private GridLayout grid(LinearLayout box) {
        return grid(box, 4);
    }

    private GridLayout grid(LinearLayout box, int columns) {
        GridLayout grid = new GridLayout(activity);
        // In a narrow split window, wrap in pairs rather than shrink the touch targets.
        grid.setColumnCount(sheetWidth() < dp(248) ? 2 : columns);
        grid.setMotionEventSplittingEnabled(false);
        box.addView(grid, MATCH_PARENT, WRAP_CONTENT);
        return grid;
    }

    private void tile(GridLayout grid, int label, int icon, int tint, Runnable action) {
        Dialog owner = dialog;
        ImageButton button = new ImageButton(activity);
        String name = activity.getString(label);
        if (label == R.string.nav_wifi) name = activity.getString(R.string.nav_wifi_status, name, network());
        button.setContentDescription(name);
        button.setTooltipText(name);
        button.setImageResource(icon);
        button.setColorFilter(activity.getColor(tint));
        button.setScaleType(ImageView.ScaleType.FIT_CENTER);
        button.setStateListAnimator(null);
        button.setBackground(background(tint));
        button.setPadding(dp(8), dp(16), dp(8), dp(16));
        button.setOnClickListener(v -> select(owner, action));
        GridLayout.LayoutParams cell = new GridLayout.LayoutParams();
        cell.width = 0;
        cell.height = dp(60);
        cell.columnSpec = GridLayout.spec(GridLayout.UNDEFINED, GridLayout.FILL, 1f);
        cell.setMargins(dp(4), dp(4), dp(4), dp(4));
        grid.addView(button, cell);
    }

    private LinearLayout sheet(int title) {
        dialog = new Dialog(activity, R.style.Idroid_Dialog);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setTitle(title);
        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setMotionEventSplittingEnabled(false);
        if (Build.VERSION.SDK_INT >= 28) box.setAccessibilityPaneTitle(activity.getText(title));
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(box);
        dialog.setContentView(scroll);
        dialog.setCanceledOnTouchOutside(true);
        Window w = dialog.getWindow();
        w.setBackgroundDrawable(ui.sheet(dp(26)));
        if (Build.VERSION.SDK_INT >= 31) w.setBackgroundBlurRadius(dp(20));
        w.setLayout(sheetWidth(), WRAP_CONTENT);
        return box;
    }

    private void present() {
        dialog.setOnDismissListener(d -> {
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
        if (device != Device.PHONE || !Installer.quickAction(activity, (byte)command)) unavailable();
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
        if (!active || changingPower || Device.current(activity) != device
                || (dialog != null && dialog.isShowing())) return;
        LinearLayout box = sheet(R.string.nav_title);
        box.setPadding(dp(9), dp(9), dp(9), dp(9));
        if (device != Device.PHONE) {
            companionActions(box);
            present();
            return;
        }
        GridLayout nav = grid(box);
        tile(nav, R.string.nav_back, R.drawable.ic_tray_back, R.color.quick_navigation, () -> {
            if (panel.backStart(0, panel.getHeight() / 2f)) panel.backEnd(true);
        });
        tile(nav, R.string.nav_home, R.drawable.action_home, R.color.quick_navigation, panel::home);
        tile(nav, R.string.nav_switcher, R.drawable.ic_tray_switcher, R.color.quick_navigation, panel::appSwitcher);
        tile(nav, R.string.nav_switch, R.drawable.nav_switch, R.color.quick_icon,
                () -> SettingsActivity.open(activity, true));

        View divider = new View(activity);
        divider.setBackgroundColor(activity.getColor(R.color.quick_divider));
        LinearLayout.LayoutParams rule = new LinearLayout.LayoutParams(MATCH_PARENT, dp(1));
        rule.setMargins(dp(8), dp(8), dp(8), dp(8));
        box.addView(divider, rule);

        GridLayout tools = grid(box);
        tile(tools, R.string.nav_control, R.drawable.nav_control, R.color.quick_icon,
                () -> guest('C'));
        tile(tools, R.string.nav_notifications, R.drawable.action_notifications, R.color.quick_icon,
                () -> guest('N'));
        tile(tools, R.string.nav_wifi, R.drawable.nav_wifi, R.color.quick_icon, () -> guest('W'));
        tile(tools, R.string.nav_location, R.drawable.nav_location, R.color.quick_icon, () -> guest('L'));
        tile(tools, R.string.nav_enable_assist, R.drawable.nav_assist, R.color.quick_icon, () -> guest('E'));
        tile(tools, R.string.nav_settings, R.drawable.action_settings, R.color.quick_icon,
                () -> SettingsActivity.open(activity, false));
        tile(tools, R.string.nav_restart, R.drawable.action_restart, R.color.quick_restart,
                () -> confirmPower(true));
        tile(tools, R.string.nav_shutdown, R.drawable.action_shutdown, R.color.quick_shutdown,
                () -> confirmPower(false));
        present();
    }

    // Other systems use their own panel controls; never forward them to the iPhone helper.
    private void companionActions(LinearLayout box) {
        GridLayout row = grid(box, device == Device.MAC ? 3 : 4);
        switch (device) {
            case PAD:
                tile(row, R.string.nav_home, R.drawable.action_home, R.color.quick_navigation, panel::home);
                tile(row, panel.padZoomLabel(), R.drawable.action_zoom, R.color.quick_icon, panel::togglePadZoom);
                break;
            case MAC:
                tile(row, R.string.nav_mac_keyboard, R.drawable.action_keyboard, R.color.quick_icon,
                        activity::toggleMacQuickKeyboard);
                break;
            case WATCH:
                tile(row, R.string.nav_watch_crown, R.drawable.action_crown, R.color.quick_navigation, panel::home);
                tile(row, R.string.nav_watch_side, R.drawable.action_side_button, R.color.quick_icon,
                        panel::pressWatchSideButton);
                break;
            default:
                throw new IllegalStateException("No companion actions for " + device);
        }
        tile(row, R.string.nav_switch, R.drawable.nav_switch, R.color.quick_icon,
                () -> SettingsActivity.open(activity, true));
        tile(row, R.string.nav_settings, R.drawable.action_settings, R.color.quick_icon,
                () -> SettingsActivity.open(activity, false));
    }

    private Button choice(LinearLayout row, int label, int tint, Runnable action) {
        Dialog owner = dialog;
        Button button = new Button(activity);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextColor(activity.getColor(tint));
        button.setMinWidth(0);
        button.setMinimumWidth(0);
        button.setMinHeight(dp(48));
        button.setStateListAnimator(null);
        button.setBackground(background(tint));
        button.setPadding(dp(6), dp(8), dp(6), dp(8));
        button.setOnClickListener(v -> select(owner, action));
        LinearLayout.LayoutParams cell = new LinearLayout.LayoutParams(0, MATCH_PARENT, 1);
        if (row.getChildCount() != 0) cell.setMarginStart(dp(8));
        row.addView(button, cell);
        return button;
    }

    private void confirmPower(boolean restart) {
        int boot = Kernel.generation();
        int title = restart ? R.string.nav_confirm_restart : R.string.nav_confirm_shutdown;
        int detail = restart ? R.string.nav_restart_detail : R.string.nav_shutdown_detail;
        LinearLayout box = sheet(title);
        box.setPadding(dp(18), dp(18), dp(18), dp(18));
        TextView heading = ui.label(box, activity.getText(title), 19, ui.textPrimary);
        heading.setTypeface(Typeface.DEFAULT_BOLD);
        if (Build.VERSION.SDK_INT >= 28) heading.setAccessibilityHeading(true);
        ui.label(box, activity.getText(detail), 14, activity.getColor(R.color.quick_icon))
                .setPadding(0, dp(8), 0, dp(16));
        LinearLayout buttons = new LinearLayout(activity);
        buttons.setBaselineAligned(false);
        buttons.setMotionEventSplittingEnabled(false);
        box.addView(buttons, MATCH_PARENT, WRAP_CONTENT);
        Button cancel = choice(buttons, android.R.string.cancel, R.color.text_primary, null);
        choice(buttons, restart ? R.string.nav_restart : R.string.nav_shutdown,
                restart ? R.color.quick_restart : R.color.quick_shutdown,
                () -> changePower(boot, restart));
        present();
        cancel.requestFocus();
    }

    private void changePower(int boot, boolean restart) {
        changingPower = true;
        updateButton();
        Context app = activity.getApplicationContext();
        new Thread(() -> {
            Kernel.PowerResult result = Kernel.changePhonePower(app, boot, restart);
            activity.runOnUiThread(() -> {
                if (activity.isFinishing() || activity.isDestroyed()) return;
                if (result == Kernel.PowerResult.CHANGED) {
                    activity.recreate();
                    return;
                }
                changingPower = false;
                updateButton();
                if (result == Kernel.PowerResult.BOOT_FAILED) {
                    // Do not recreate here: onStart would retry the failed boot and hide the error.
                    panel.showFailure(activity.getString(R.string.status_failed),
                            activity.getString(R.string.status_failed_detail));
                } else if (result == Kernel.PowerResult.STOP_FAILED) {
                    Toast.makeText(activity, R.string.nav_stop_failed, Toast.LENGTH_LONG).show();
                } else unavailable();
            });
        }, restart ? "restart guest" : "shut down guest").start();
    }

    /** The host panel stays available after an explicit shutdown, without starting its links. */
    static View powerOffPage(MainActivity activity) {
        Ui ui = new Ui(activity);
        ScrollView scroll = new ScrollView(activity);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(ui.bg);
        LinearLayout page = new LinearLayout(activity);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setGravity(Gravity.CENTER);
        page.setPadding(ui.dp(24), ui.dp(24), ui.dp(24), ui.dp(24));
        scroll.addView(page);
        ImageView icon = new ImageView(activity);
        icon.setImageResource(R.drawable.action_shutdown);
        icon.setColorFilter(activity.getColor(R.color.quick_navigation));
        icon.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        page.addView(icon, ui.dp(48), ui.dp(48));
        ui.label(page, activity.getText(R.string.nav_off), 22, ui.textPrimary)
                .setPadding(0, ui.dp(16), 0, ui.dp(12));
        Button start = ui.button(page, activity.getString(R.string.nav_start), v -> {
            v.setEnabled(false);
            Kernel.powerOnPhone();
            activity.recreate();
        });
        ui.primary(start);
        return scroll;
    }
}
