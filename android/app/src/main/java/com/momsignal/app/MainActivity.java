package com.momsignal.app;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.view.View;
import android.widget.Button;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

public class MainActivity extends Activity {
    private static final int PERMISSION_REQUEST = 100;
    private boolean connectionReceiverRegistered;
    private boolean deviceConnected;
    private boolean manuallyDisconnected;

    private final BroadcastReceiver connectionReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (MomSignalService.ACTION_CONNECTION_CHANGED.equals(intent.getAction())) {
                updateConnectionStatus(
                        intent.getBooleanExtra(MomSignalService.EXTRA_CONNECTED, false),
                        intent.getBooleanExtra(
                                MomSignalService.EXTRA_MANUALLY_DISCONNECTED, false));
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        Button disconnectButton = findViewById(R.id.disconnect_device);
        disconnectButton.setOnClickListener(view -> {
            if (manuallyDisconnected) {
                MomSignalService.reconnect(this);
            } else if (deviceConnected) {
                MomSignalService.disconnect(this);
            }
        });

        Button batteryButton = findViewById(R.id.battery_settings);
        batteryButton.setOnClickListener(view -> openBatterySettings());

        View huaweiSection = findViewById(R.id.huawei_section);
        if ("HUAWEI".equalsIgnoreCase(Build.MANUFACTURER)) {
            huaweiSection.setVisibility(View.VISIBLE);
            Button huaweiButton = findViewById(R.id.huawei_app_launch);
            huaweiButton.setOnClickListener(view -> openHuaweiAppLaunchSettings());
        }

        requestPermissionsAndStart();
    }

    @Override
    protected void onResume() {
        super.onResume();
        updateStatus();
    }

    @Override
    @SuppressLint("UnspecifiedRegisterReceiverFlag")
    protected void onStart() {
        super.onStart();
        IntentFilter filter = new IntentFilter(MomSignalService.ACTION_CONNECTION_CHANGED);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(connectionReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(connectionReceiver, filter);
        }
        connectionReceiverRegistered = true;
        boolean connected = getSharedPreferences(
                MomSignalService.PREFERENCES, MODE_PRIVATE)
                .getBoolean(MomSignalService.KEY_CONNECTED, false);
        boolean manualDisconnect = getSharedPreferences(
                MomSignalService.PREFERENCES, MODE_PRIVATE)
                .getBoolean(MomSignalService.KEY_MANUALLY_DISCONNECTED, false);
        updateConnectionStatus(connected, manualDisconnect);
    }

    @Override
    protected void onStop() {
        if (connectionReceiverRegistered) {
            unregisterReceiver(connectionReceiver);
            connectionReceiverRegistered = false;
        }
        super.onStop();
    }

    private void requestPermissionsAndStart() {
        List<String> missing = new ArrayList<>();
        if (checkSelfPermission(Manifest.permission.READ_PHONE_STATE)
                != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.READ_PHONE_STATE);
        }
        if (android.os.Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.POST_NOTIFICATIONS);
        }

        if (missing.isEmpty()) {
            MomSignalService.start(this);
            updateStatus();
        } else {
            requestPermissions(missing.toArray(new String[0]), PERMISSION_REQUEST);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions,
                                           int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == PERMISSION_REQUEST
                && checkSelfPermission(Manifest.permission.READ_PHONE_STATE)
                == PackageManager.PERMISSION_GRANTED) {
            MomSignalService.start(this);
        }
        updateStatus();
    }

    private void updateStatus() {
        TextView status = findViewById(R.id.service_status);
        boolean phonePermission = checkSelfPermission(Manifest.permission.READ_PHONE_STATE)
                == PackageManager.PERMISSION_GRANTED;
        status.setText(phonePermission
                ? R.string.service_enabled
                : R.string.phone_permission_required);
    }

    private void updateConnectionStatus(boolean connected, boolean manualDisconnect) {
        deviceConnected = connected;
        manuallyDisconnected = manualDisconnect;
        TextView connectionStatus = findViewById(R.id.device_connection_status);
        connectionStatus.setText(connected
                ? R.string.device_connected
                : R.string.device_disconnected);
        connectionStatus.setTextColor(connected
                ? Color.rgb(0, 128, 0)
                : Color.rgb(190, 0, 0));
        Button disconnectButton = findViewById(R.id.disconnect_device);
        disconnectButton.setText(manualDisconnect
                ? R.string.reconnect_device
                : R.string.disconnect_device);
        disconnectButton.setVisibility(
                connected || manualDisconnect ? View.VISIBLE : View.GONE);
    }

    private void openBatterySettings() {
        try {
            startActivity(new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS));
        } catch (RuntimeException error) {
            Intent intent = new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS);
            intent.setData(Uri.parse("package:" + getPackageName()));
            startActivity(intent);
        }
    }

    private void openHuaweiAppLaunchSettings() {
        String[] activityNames = {
                "com.huawei.systemmanager.startupmgr.ui.StartupNormalAppListActivity",
                "com.huawei.systemmanager.optimize.process.ProtectActivity"
        };

        for (String activityName : activityNames) {
            try {
                Intent intent = new Intent();
                intent.setComponent(new ComponentName(
                        "com.huawei.systemmanager", activityName));
                startActivity(intent);
                return;
            } catch (RuntimeException ignored) {
                // EMUI releases use different internal settings activities.
            }
        }
        openBatterySettings();
    }
}
