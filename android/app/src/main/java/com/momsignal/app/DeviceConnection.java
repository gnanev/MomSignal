package com.momsignal.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.net.InetAddress;
import java.util.ArrayDeque;
import java.util.UUID;

import okhttp3.OkHttpClient;
import okhttp3.Request;
import okhttp3.Response;
import okhttp3.WebSocket;
import okhttp3.WebSocketListener;

final class DeviceConnection {
    interface Listener {
        void onConnectionChanged(boolean connected);
    }

    private static final String TAG = "DeviceConnection";
    private static final String SERVICE_TYPE = "_momsignal._tcp.";
    private static final long RECONNECT_DELAY_MS = 5_000;
    private static final long HEARTBEAT_INTERVAL_MS = 1_000;
    private static final long HEARTBEAT_TIMEOUT_MS = 2_000;
    private static final long DIRECT_FALLBACK_DELAY_MS = 2_000;
    private static final String ENDPOINT_PREFERENCES = "device_endpoint";
    private static final String KEY_LAST_HOST = "last_host";
    private static final String KEY_LAST_PORT = "last_port";
    private static final String EMULATOR_FALLBACK_HOST = "192.168.88.59";

    private final NsdManager nsdManager;
    private final WifiManager.MulticastLock multicastLock;
    private final OkHttpClient httpClient = new OkHttpClient();
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Listener listener;
    private final SharedPreferences endpointPreferences;

    private NsdManager.DiscoveryListener discoveryListener;
    private WebSocket webSocket;
    private final ArrayDeque<Boolean> pendingStates = new ArrayDeque<>();
    private String inFlightId;
    private String heartbeatId;
    private long heartbeatSentAtMs;
    private boolean running;
    private boolean resolving;
    private boolean connected;

    DeviceConnection(Context context, Listener listener) {
        this.listener = listener;
        endpointPreferences = context.getSharedPreferences(
                ENDPOINT_PREFERENCES, Context.MODE_PRIVATE);
        nsdManager = (NsdManager) context.getSystemService(Context.NSD_SERVICE);
        WifiManager wifiManager =
                (WifiManager) context.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        multicastLock = wifiManager.createMulticastLock("MomSignal-mDNS");
        multicastLock.setReferenceCounted(false);
    }

    void start() {
        if (running) {
            return;
        }
        running = true;
        multicastLock.acquire();
        startDiscovery();
    }

    void stop() {
        running = false;
        handler.removeCallbacksAndMessages(null);
        stopDiscovery();
        if (webSocket != null) {
            webSocket.close(1000, "service stopped");
            webSocket = null;
        }
        setConnected(false);
        if (multicastLock.isHeld()) {
            multicastLock.release();
        }
        httpClient.dispatcher().executorService().shutdown();
        httpClient.connectionPool().evictAll();
    }

    void setRinging(boolean ringing) {
        pendingStates.addLast(ringing);
        sendPendingState();
    }

    private void startDiscovery() {
        if (!running || discoveryListener != null) {
            return;
        }
        discoveryListener = new NsdManager.DiscoveryListener() {
            @Override
            public void onDiscoveryStarted(String serviceType) {
                Log.i(TAG, "Looking for MomSignal");
            }

            @Override
            public void onServiceFound(NsdServiceInfo serviceInfo) {
                handler.post(() -> resolve(serviceInfo));
            }

            @Override
            public void onServiceLost(NsdServiceInfo serviceInfo) {
                Log.i(TAG, "MomSignal service disappeared");
            }

            @Override
            public void onDiscoveryStopped(String serviceType) {
            }

            @Override
            public void onStartDiscoveryFailed(String serviceType, int errorCode) {
                Log.w(TAG, "mDNS discovery failed: " + errorCode);
                handler.post(DeviceConnection.this::scheduleReconnect);
            }

            @Override
            public void onStopDiscoveryFailed(String serviceType, int errorCode) {
                Log.w(TAG, "Could not stop mDNS discovery: " + errorCode);
            }
        };

        try {
            nsdManager.discoverServices(
                    SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, discoveryListener);
            handler.removeCallbacks(directFallbackRunnable);
            handler.postDelayed(directFallbackRunnable, DIRECT_FALLBACK_DELAY_MS);
        } catch (RuntimeException error) {
            Log.w(TAG, "Could not start mDNS discovery", error);
            discoveryListener = null;
            scheduleReconnect();
        }
    }

    private void resolve(NsdServiceInfo serviceInfo) {
        if (!running || resolving || webSocket != null) {
            return;
        }
        resolving = true;
        nsdManager.resolveService(serviceInfo, new NsdManager.ResolveListener() {
            @Override
            public void onResolveFailed(NsdServiceInfo info, int errorCode) {
                handler.post(() -> {
                    resolving = false;
                    Log.w(TAG, "Could not resolve MomSignal: " + errorCode);
                });
            }

            @Override
            public void onServiceResolved(NsdServiceInfo info) {
                handler.post(() -> {
                    resolving = false;
                    connect(info);
                });
            }
        });
    }

    private void connect(NsdServiceInfo info) {
        InetAddress address = info.getHost();
        if (address == null || info.getPort() <= 0) {
            return;
        }
        connect(address.getHostAddress(), info.getPort());
    }

    private void connect(String address, int port) {
        if (!running || webSocket != null || address == null || address.isEmpty()
                || port <= 0) {
            return;
        }

        stopDiscovery();
        String host = address;
        if (host.contains(":")) {
            host = "[" + host.replace("%", "%25") + "]";
        }
        String url = "ws://" + host + ":" + port + "/ws";
        Request request = new Request.Builder().url(url).build();
        webSocket = httpClient.newWebSocket(request, new WebSocketListener() {
            @Override
            public void onOpen(WebSocket socket, Response response) {
                handler.post(() -> {
                    if (!running) {
                        socket.close(1000, "service stopped");
                        return;
                    }
                    webSocket = socket;
                    endpointPreferences.edit()
                            .putString(KEY_LAST_HOST, address)
                            .putInt(KEY_LAST_PORT, port)
                            .apply();
                    setConnected(true);
                    sendPendingState();
                    handler.removeCallbacks(heartbeatRunnable);
                    handler.postDelayed(heartbeatRunnable, HEARTBEAT_INTERVAL_MS);
                });
            }

            @Override
            public void onClosed(WebSocket socket, int code, String reason) {
                handler.post(() -> connectionLost(socket));
            }

            @Override
            public void onMessage(WebSocket socket, String text) {
                handler.post(() -> handleResponse(text));
            }

            @Override
            public void onFailure(WebSocket socket, Throwable error, Response response) {
                Log.w(TAG, "WebSocket connection failed", error);
                handler.post(() -> connectionLost(socket));
            }
        });
    }

    private void connectionLost(WebSocket socket) {
        if (webSocket != socket) {
            return;
        }
        webSocket = null;
        inFlightId = null;
        heartbeatId = null;
        handler.removeCallbacks(heartbeatRunnable);
        setConnected(false);
        scheduleReconnect();
    }

    private void scheduleReconnect() {
        stopDiscovery();
        if (running) {
            handler.removeCallbacks(reconnectRunnable);
            handler.postDelayed(reconnectRunnable, RECONNECT_DELAY_MS);
        }
    }

    private final Runnable reconnectRunnable = this::startDiscovery;

    private final Runnable directFallbackRunnable = this::tryDirectFallback;

    private void tryDirectFallback() {
        if (!running || webSocket != null) {
            return;
        }

        String host = endpointPreferences.getString(KEY_LAST_HOST, null);
        int port = endpointPreferences.getInt(KEY_LAST_PORT, 80);
        if ((host == null || host.isEmpty()) && isRunningOnEmulator()) {
            host = EMULATOR_FALLBACK_HOST;
            port = 80;
        }
        if (host != null && !host.isEmpty()) {
            Log.i(TAG, "Trying direct device address " + host + ":" + port);
            connect(host, port);
        }
    }

    private final Runnable heartbeatRunnable = new Runnable() {
        @Override
        public void run() {
            if (!running || !connected || webSocket == null) {
                return;
            }

            if (heartbeatId != null) {
                long elapsed = SystemClock.elapsedRealtime() - heartbeatSentAtMs;
                if (elapsed >= HEARTBEAT_TIMEOUT_MS) {
                    WebSocket staleSocket = webSocket;
                    Log.w(TAG, "Device heartbeat timed out");
                    connectionLost(staleSocket);
                    staleSocket.cancel();
                } else {
                    handler.postDelayed(this, HEARTBEAT_TIMEOUT_MS - elapsed);
                }
                return;
            }

            sendHeartbeat();
        }
    };

    private void stopDiscovery() {
        handler.removeCallbacks(directFallbackRunnable);
        if (discoveryListener == null) {
            return;
        }
        try {
            nsdManager.stopServiceDiscovery(discoveryListener);
        } catch (RuntimeException error) {
            Log.w(TAG, "Could not stop mDNS discovery", error);
        }
        discoveryListener = null;
        resolving = false;
    }

    private static boolean isRunningOnEmulator() {
        return Build.FINGERPRINT.contains("generic")
                || Build.MODEL.contains("sdk_gphone")
                || Build.PRODUCT.contains("sdk");
    }

    private void sendPendingState() {
        if (!connected || webSocket == null || pendingStates.isEmpty()
                || inFlightId != null) {
            return;
        }
        boolean ringing = pendingStates.peekFirst();
        try {
            String messageId = UUID.randomUUID().toString();
            JSONObject message = new JSONObject();
            message.put("type", "command");
            message.put("id", messageId);
            message.put("command", ringing
                    ? "phone_ringing_started"
                    : "phone_ringing_stopped");
            if (webSocket.send(message.toString())) {
                inFlightId = messageId;
            }
        } catch (JSONException error) {
            Log.e(TAG, "Could not create call-state message", error);
        }
    }

    private void sendHeartbeat() {
        if (!connected || webSocket == null || heartbeatId != null) {
            return;
        }
        try {
            String messageId = UUID.randomUUID().toString();
            JSONObject message = new JSONObject();
            message.put("type", "command");
            message.put("id", messageId);
            message.put("command", "ping");
            if (webSocket.send(message.toString())) {
                heartbeatId = messageId;
                heartbeatSentAtMs = SystemClock.elapsedRealtime();
                handler.postDelayed(heartbeatRunnable, HEARTBEAT_TIMEOUT_MS);
            } else {
                WebSocket staleSocket = webSocket;
                connectionLost(staleSocket);
                staleSocket.cancel();
            }
        } catch (JSONException error) {
            Log.e(TAG, "Could not create heartbeat message", error);
        }
    }

    private void handleResponse(String text) {
        try {
            JSONObject response = new JSONObject(text);
            if (!"response".equals(response.optString("type"))) {
                return;
            }
            String responseId = response.optString("id");

            if (heartbeatId != null && heartbeatId.equals(responseId)) {
                heartbeatId = null;
                handler.removeCallbacks(heartbeatRunnable);
                handler.postDelayed(heartbeatRunnable, HEARTBEAT_INTERVAL_MS);
                return;
            }

            if (inFlightId == null || !inFlightId.equals(responseId)) {
                return;
            }
            if (!response.optBoolean("success")) {
                Log.e(TAG, "Device rejected call-state update: "
                        + response.optString("error"));
            }
            pendingStates.removeFirst();
            inFlightId = null;
            sendPendingState();
        } catch (JSONException error) {
            Log.w(TAG, "Ignoring invalid device response", error);
        }
    }

    private void setConnected(boolean connected) {
        if (this.connected == connected) {
            return;
        }
        this.connected = connected;
        listener.onConnectionChanged(connected);
    }
}
