package com.momsignal.app;

import android.Manifest;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.telephony.PhoneStateListener;
import android.telephony.TelephonyCallback;
import android.telephony.TelephonyManager;

public class MomSignalService extends Service implements DeviceConnection.Listener {
    static final String ACTION_CONNECTION_CHANGED =
            "com.momsignal.app.action.CONNECTION_CHANGED";
    static final String EXTRA_CONNECTED = "connected";
    static final String EXTRA_MANUALLY_DISCONNECTED = "manually_disconnected";
    static final String PREFERENCES = "momsignal_state";
    static final String KEY_CONNECTED = "device_connected";
    static final String KEY_MANUALLY_DISCONNECTED = "manually_disconnected";

    private static final String ACTION_CONNECT = "com.momsignal.app.action.CONNECT";
    private static final String ACTION_DISCONNECT = "com.momsignal.app.action.DISCONNECT";
    private static final String CHANNEL_ID = "momsignal_monitoring";
    private static final int NOTIFICATION_ID = 1;

    private TelephonyManager telephonyManager;
    private TelephonyCallback telephonyCallback;
    private PhoneStateListener legacyPhoneListener;
    private DeviceConnection deviceConnection;
    private boolean ringing;
    private boolean manuallyDisconnected;

    public static void start(Context context) {
        Intent intent = new Intent(context, MomSignalService.class);
        context.startForegroundService(intent);
    }

    public static void reconnect(Context context) {
        Intent intent = new Intent(context, MomSignalService.class);
        intent.setAction(ACTION_CONNECT);
        context.startForegroundService(intent);
    }

    public static void disconnect(Context context) {
        Intent intent = new Intent(context, MomSignalService.class);
        intent.setAction(ACTION_DISCONNECT);
        context.startService(intent);
    }

    @Override
    public void onCreate() {
        super.onCreate();
        manuallyDisconnected = getSharedPreferences(PREFERENCES, MODE_PRIVATE)
                .getBoolean(KEY_MANUALLY_DISCONNECTED, false);
        createNotificationChannel();
        startAsForeground(false);
        publishConnectionState(false);

        if (!manuallyDisconnected) {
            startDeviceConnection();
        }
        registerCallStateListener();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_DISCONNECT.equals(intent.getAction())) {
            disconnectDevice();
        } else if (intent != null && ACTION_CONNECT.equals(intent.getAction())) {
            startDeviceConnection();
        } else if (!manuallyDisconnected) {
            startDeviceConnection();
        }
        return START_STICKY;
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onDestroy() {
        unregisterCallStateListener();
        if (deviceConnection != null) {
            deviceConnection.stop();
            deviceConnection = null;
        }
        publishConnectionState(false);
        super.onDestroy();
    }

    @Override
    public void onConnectionChanged(boolean connected) {
        publishConnectionState(connected);
        startAsForeground(connected);
    }

    private void startDeviceConnection() {
        manuallyDisconnected = false;
        publishConnectionState(false);
        if (deviceConnection == null) {
            deviceConnection = new DeviceConnection(this, this);
            deviceConnection.start();
            deviceConnection.setRinging(ringing);
        }
        startAsForeground(false);
    }

    private void disconnectDevice() {
        manuallyDisconnected = true;
        if (deviceConnection != null) {
            deviceConnection.stop();
            deviceConnection = null;
        }
        publishConnectionState(false);
        startAsForeground(false);
    }

    private void publishConnectionState(boolean connected) {
        getSharedPreferences(PREFERENCES, MODE_PRIVATE)
                .edit()
                .putBoolean(KEY_CONNECTED, connected)
                .putBoolean(KEY_MANUALLY_DISCONNECTED, manuallyDisconnected)
                .apply();

        Intent update = new Intent(ACTION_CONNECTION_CHANGED);
        update.setPackage(getPackageName());
        update.putExtra(EXTRA_CONNECTED, connected);
        update.putExtra(EXTRA_MANUALLY_DISCONNECTED, manuallyDisconnected);
        sendBroadcast(update);
    }

    private void registerCallStateListener() {
        if (checkSelfPermission(Manifest.permission.READ_PHONE_STATE)
                != PackageManager.PERMISSION_GRANTED) {
            stopSelf();
            return;
        }

        telephonyManager = (TelephonyManager) getSystemService(TELEPHONY_SERVICE);
        if (Build.VERSION.SDK_INT >= 31) {
            telephonyCallback = new CallStateCallback();
            telephonyManager.registerTelephonyCallback(getMainExecutor(), telephonyCallback);
        } else {
            legacyPhoneListener = new PhoneStateListener() {
                @Override
                public void onCallStateChanged(int state, String phoneNumber) {
                    handleCallState(state);
                }
            };
            telephonyManager.listen(legacyPhoneListener, PhoneStateListener.LISTEN_CALL_STATE);
        }
    }

    private void unregisterCallStateListener() {
        if (telephonyManager == null) {
            return;
        }
        if (Build.VERSION.SDK_INT >= 31 && telephonyCallback != null) {
            telephonyManager.unregisterTelephonyCallback(telephonyCallback);
        } else if (legacyPhoneListener != null) {
            telephonyManager.listen(legacyPhoneListener, PhoneStateListener.LISTEN_NONE);
        }
    }

    private void handleCallState(int state) {
        boolean nowRinging = state == TelephonyManager.CALL_STATE_RINGING;
        if (nowRinging == ringing) {
            return;
        }
        ringing = nowRinging;
        if (deviceConnection != null) {
            deviceConnection.setRinging(ringing);
        }
    }

    private void createNotificationChannel() {
        NotificationChannel channel = new NotificationChannel(
                CHANNEL_ID,
                getString(R.string.notification_channel),
                NotificationManager.IMPORTANCE_LOW);
        getSystemService(NotificationManager.class).createNotificationChannel(channel);
    }

    private void startAsForeground(boolean connected) {
        Intent openApp = new Intent(this, MainActivity.class);
        PendingIntent pendingIntent = PendingIntent.getActivity(
                this, 0, openApp, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        Notification notification = new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(connected
                        ? R.drawable.ic_status_phone
                        : R.drawable.ic_status_phone_disconnected)
                .setContentTitle(getString(R.string.notification_title))
                .setContentText(getString(connected
                        ? R.string.notification_connected
                        : manuallyDisconnected
                                ? R.string.notification_disconnected
                                : R.string.notification_searching))
                .setContentIntent(pendingIntent)
                .setOngoing(true)
                .build();

        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIFICATION_ID, notification,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE);
        } else {
            startForeground(NOTIFICATION_ID, notification);
        }
    }

    @android.annotation.TargetApi(31)
    private final class CallStateCallback extends TelephonyCallback
            implements TelephonyCallback.CallStateListener {
        @Override
        public void onCallStateChanged(int state) {
            handleCallState(state);
        }
    }
}
