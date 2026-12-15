package ru.cgb.aibt;

import android.Manifest;
import android.annotation.SuppressLint;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelUuid;
import android.text.TextUtils;
import android.widget.Button;
import android.widget.EditText;
import android.widget.TextView;
import android.widget.Toast;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.appcompat.app.AppCompatActivity;
import androidx.core.app.ActivityCompat;
import androidx.core.content.ContextCompat;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.text.Normalizer;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.regex.Pattern;

/**
 * Companion: BLE AI only (CGB-AI NUS). SoftAP CGB-WATCH is Notes photos on the watch —
 * not used by this AI path. Watch notifies Q:&lt;text&gt;\n ; phone writes A:/E: lines.
 */
public class MainActivity extends AppCompatActivity {

    public static final UUID NUS_SERVICE = UUID.fromString("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
    public static final UUID NUS_TX = UUID.fromString("6E400003-B5A3-F393-E0A9-E50E24DCCA9E");
    public static final UUID NUS_RX = UUID.fromString("6E400002-B5A3-F393-E0A9-E50E24DCCA9E");
    public static final UUID CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");

    private static final String ADV_NAME = "CGB-AI";
    private static final String WATCH_AP = "CGB-WATCH";
    private static final String SOFTAP_BASE = "http://192.168.4.1";
    private static final String PREFS = "cgb_ai_bt";
    private static final String KEY_OPENAI = "openai_key";
    private static final String KEY_LAST_ADDR = "last_ble_addr";
    private static final int REQ_PERMS = 42;
    /** Fast retry after watch sleep drops GATT — watch re-advertises on wake. */
    private static final long RECONNECT_DELAY_MS = 900;
    /** Max UTF-8 bytes per BLE write (below default ATT). Never split mid-codepoint. */
    private static final int BLE_CHUNK_BYTES = 72;
    /** Max UTF-8 bytes of answer text per A: line (watch reassembles lines). */
    private static final int A_LINE_PAYLOAD = 96;

    private TextView statusText;
    private TextView answerText;
    private TextView logText;
    private EditText apiKeyEdit;
    private EditText askEdit;
    private Button btnConnect;
    private Button btnDisconnect;
    private Button btnSoftAp;
    private Button btnAsk;
    private boolean notifyReady;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService net = Executors.newSingleThreadExecutor();
    private final StringBuilder qAcc = new StringBuilder();
    private final StringBuilder logBuf = new StringBuilder();
    private final Object writeLock = new Object();
    private CountDownLatch writeLatch;
    private final AtomicInteger lastWriteStatus = new AtomicInteger(BluetoothGatt.GATT_SUCCESS);

    private BluetoothAdapter btAdapter;
    private BluetoothLeScanner scanner;
    private BluetoothGatt gatt;
    private BluetoothGattCharacteristic rxChar;
    private BluetoothGattCharacteristic txChar;
    private boolean scanning;
    private boolean connected;
    private boolean softApMode;
    private boolean softApBusy;
    private long lastSoftApQid = -1;
    private Network softApNetwork;
    private Network cellularNetwork;
    private ConnectivityManager.NetworkCallback softApCb;
    private ConnectivityManager.NetworkCallback cellCb;
    /** false only after user taps Стоп — otherwise auto-rescan/reconnect. */
    private boolean userWantsBleLink = true;
    private String lastBleAddr = "";
    private boolean reconnectScheduled;

    private final Runnable reconnectRunnable = () -> {
        reconnectScheduled = false;
        if (!userWantsBleLink || connected || softApMode) return;
        if (btAdapter == null || !btAdapter.isEnabled()) {
            scheduleBleReconnect(4000);
            return;
        }
        log("Авто‑переподключение…");
        setStatus("Поиск CGB-AI…");
        tryConnectKnownOrScan();
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        statusText = findViewById(R.id.statusText);
        answerText = findViewById(R.id.answerText);
        logText = findViewById(R.id.logText);
        apiKeyEdit = findViewById(R.id.apiKeyEdit);
        askEdit = findViewById(R.id.askEdit);
        btnConnect = findViewById(R.id.btnConnect);
        btnDisconnect = findViewById(R.id.btnDisconnect);
        btnSoftAp = findViewById(R.id.btnSoftAp);
        btnAsk = findViewById(R.id.btnAsk);
        Button btnSaveKey = findViewById(R.id.btnSaveKey);

        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        apiKeyEdit.setText(sp.getString(KEY_OPENAI, ""));
        lastBleAddr = sp.getString(KEY_LAST_ADDR, "");

        BluetoothManager bm = (BluetoothManager) getSystemService(Context.BLUETOOTH_SERVICE);
        btAdapter = bm != null ? bm.getAdapter() : null;

        // SoftAP is Notes photos only — hide from AI primary path.
        if (btnSoftAp != null) btnSoftAp.setVisibility(android.view.View.GONE);
        btnConnect.setOnClickListener(v -> startConnectFlow());
        btnDisconnect.setOnClickListener(v -> {
            userWantsBleLink = false;
            ui.removeCallbacks(reconnectRunnable);
            reconnectScheduled = false;
            disconnectAll();
        });
        btnAsk.setOnClickListener(v -> askFromPhoneUi());
        btnSaveKey.setOnClickListener(v -> {
            String k = apiKeyEdit.getText() != null ? apiKeyEdit.getText().toString().trim() : "";
            sp.edit().putString(KEY_OPENAI, k).apply();
            toast(k.isEmpty() ? "Ключ очищен — Википедия" : "OpenAI ключ сохранён");
            log("Ключ API: " + (k.isEmpty() ? "нет (Википедия)" : "OpenAI"));
        });

        setStatus("Ожидание");
        log("BLE AI: откройте AI на часах. Переподключение автоматическое.");
        bindCellularForAi();
        // Auto-start link if we already paired before (no Connect tap needed).
        ui.postDelayed(() -> {
            if (userWantsBleLink && !connected) startConnectFlow();
        }, 600);
    }

    private void scheduleBleReconnect(long delayMs) {
        if (!userWantsBleLink || softApMode) return;
        if (reconnectScheduled) return;
        reconnectScheduled = true;
        ui.removeCallbacks(reconnectRunnable);
        ui.postDelayed(reconnectRunnable, delayMs);
    }

    @SuppressLint("MissingPermission")
    private void tryConnectKnownOrScan() {
        if (!ensurePermissions()) return;
        stopScan();
        if (lastBleAddr != null && !lastBleAddr.isEmpty() && btAdapter != null) {
            try {
                BluetoothDevice dev = btAdapter.getRemoteDevice(lastBleAddr);
                setStatus("Переподключение…");
                log("Известный адрес " + lastBleAddr);
                if (gatt != null) {
                    try { gatt.close(); } catch (Exception ignored) {}
                    gatt = null;
                }
                // autoConnect=true helps recover after watch reboot / leave AI
                gatt = dev.connectGatt(this, true, gattCb, BluetoothDevice.TRANSPORT_LE);
                // Also scan in parallel in case address stale
                ui.postDelayed(() -> {
                    if (userWantsBleLink && !connected) startScan();
                }, 5000);
                return;
            } catch (Exception e) {
                log("known connect: " + e.getMessage());
            }
        }
        startScan();
    }

    private ConnectivityManager cm() {
        return (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
    }

    /** Keep a cellular Network handle so SoftAP Wi‑Fi does not starve LLM HTTPS. */
    private void bindCellularForAi() {
        ConnectivityManager cm = cm();
        if (cm == null) return;
        try {
            if (cellCb != null) {
                try { cm.unregisterNetworkCallback(cellCb); } catch (Exception ignored) {}
                cellCb = null;
            }
            NetworkRequest req = new NetworkRequest.Builder()
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                    .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                    .build();
            cellCb = new ConnectivityManager.NetworkCallback() {
                @Override public void onAvailable(@NonNull Network network) {
                    cellularNetwork = network;
                    ui.post(() -> log("LTE/мобильные: сеть готова"));
                }
                @Override public void onLost(@NonNull Network network) {
                    if (network.equals(cellularNetwork)) cellularNetwork = null;
                }
            };
            cm.requestNetwork(req, cellCb);
        } catch (Exception e) {
            log("cellular bind: " + e.getMessage());
        }
    }

    /** Wait until cellular Network is available (Xiaomi SoftAP often needs this). */
    private boolean ensureCellular(long timeoutMs) {
        if (cellularNetwork != null && networkHasInternet(cellularNetwork)) return true;
        bindCellularForAi();
        long deadline = System.currentTimeMillis() + timeoutMs;
        while (System.currentTimeMillis() < deadline) {
            if (cellularNetwork != null) return true;
            // Fallback: scan all networks for cellular+internet
            Network found = findCellularNetwork();
            if (found != null) {
                cellularNetwork = found;
                return true;
            }
            try { Thread.sleep(250); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
                return false;
            }
        }
        Network found = findCellularNetwork();
        if (found != null) {
            cellularNetwork = found;
            return true;
        }
        return cellularNetwork != null;
    }

    @Nullable
    private Network findCellularNetwork() {
        ConnectivityManager cm = cm();
        if (cm == null) return null;
        for (Network n : cm.getAllNetworks()) {
            NetworkCapabilities caps = cm.getNetworkCapabilities(n);
            if (caps == null) continue;
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)
                    && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)) {
                return n;
            }
        }
        return null;
    }

    private boolean networkHasInternet(@Nullable Network n) {
        if (n == null) return false;
        ConnectivityManager cm = cm();
        if (cm == null) return false;
        NetworkCapabilities caps = cm.getNetworkCapabilities(n);
        return caps != null && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET);
    }

    /** Pick Wi‑Fi Network that can reach watch SoftAP 192.168.4.1. */
    @Nullable
    private Network findWatchSoftApNetwork() {
        ConnectivityManager cm = cm();
        if (cm == null) return null;
        if (softApNetwork != null && probeWatch(softApNetwork)) return softApNetwork;
        for (Network n : cm.getAllNetworks()) {
            NetworkCapabilities caps = cm.getNetworkCapabilities(n);
            if (caps == null || !caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) continue;
            if (probeWatch(n)) {
                softApNetwork = n;
                return n;
            }
        }
        // Last resort: default connection (phone already on CGB-WATCH)
        if (probeWatch(null)) return null;
        return null;
    }

    private boolean probeWatch(@Nullable Network n) {
        try {
            URL u = new URL(SOFTAP_BASE + "/api/ai/status");
            HttpURLConnection c = n != null
                    ? (HttpURLConnection) n.openConnection(u)
                    : (HttpURLConnection) u.openConnection();
            c.setConnectTimeout(2500);
            c.setReadTimeout(2500);
            c.setRequestProperty("Accept", "application/json");
            int code = c.getResponseCode();
            InputStream is = code >= 200 && code < 300 ? c.getInputStream() : c.getErrorStream();
            String body = readStream(is);
            c.disconnect();
            return code >= 200 && code < 300 && body != null && body.contains("\"ok\"");
        } catch (Exception e) {
            return false;
        }
    }

    private void startSoftApMode() {
        stopSoftApMode();
        disconnectBleOnly();
        softApMode = true;
        lastSoftApQid = -1;
        setStatus("SoftAP: CGB-WATCH + LTE…");
        log("Wi‑Fi → CGB-WATCH. LLM идёт через мобильные данные, ответ POST на часы.");
        toast("Включите мобильные данные");

        bindCellularForAi();
        ConnectivityManager cm = cm();
        if (cm != null) {
            try {
                NetworkRequest req = new NetworkRequest.Builder()
                        .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                        .build();
                softApCb = new ConnectivityManager.NetworkCallback() {
                    @Override public void onAvailable(@NonNull Network network) {
                        // Accept only if it really is the watch portal
                        net.execute(() -> {
                            if (probeWatch(network)) {
                                softApNetwork = network;
                                ui.post(() -> setStatus("SoftAP: часы найдены"));
                            }
                        });
                    }
                    @Override public void onLost(@NonNull Network network) {
                        if (network.equals(softApNetwork)) softApNetwork = null;
                    }
                };
                cm.requestNetwork(req, softApCb);
            } catch (Exception e) {
                log("softap bind: " + e.getMessage());
            }
        }
        net.execute(() -> {
            boolean cell = ensureCellular(12000);
            ui.post(() -> log(cell ? "Мобильный интернет: OK" : "НЕТ мобильных данных — LLM не заработает"));
            if (!cell) {
                ui.post(() -> {
                    setStatus("Включите мобильные данные");
                    toast("SoftAP без LTE = нет нейросети");
                });
            }
        });
        ui.post(softApPollRunnable);
    }

    private final Runnable softApPollRunnable = new Runnable() {
        @Override public void run() {
            if (!softApMode) return;
            net.execute(() -> {
                try {
                    pollSoftApOnce();
                } catch (Exception e) {
                    ui.post(() -> setStatus("SoftAP: " + truncate(e.getMessage(), 48)));
                }
                if (softApMode) ui.postDelayed(softApPollRunnable, 1000);
            });
        }
    };

    private void pollSoftApOnce() throws Exception {
        findWatchSoftApNetwork();
        String body;
        try {
            body = softApGet(SOFTAP_BASE + "/api/ai/pending");
        } catch (Exception e) {
            ui.post(() -> setStatus("Нет часов 192.168.4.1 — откройте AI"));
            return;
        }
        if (body == null || body.isEmpty()) {
            ui.post(() -> setStatus("SoftAP: пустой ответ часов"));
            return;
        }
        JSONObject jo = new JSONObject(body);
        boolean pending = jo.optBoolean("pending", false);
        long qid = jo.optLong("qid", 0);
        String query = jo.optString("query", "").trim();
        int clients = jo.optInt("clients", 0);
        boolean cellOk = cellularNetwork != null || findCellularNetwork() != null;
        ui.post(() -> setStatus("Часы OK · c" + clients
                + (cellOk ? " · LTE" : " · NO LTE")
                + (pending ? " · Q" : "")));
        if (!pending || query.isEmpty() || softApBusy) return;
        if (qid == lastSoftApQid) return; // only skip after successful answer
        softApBusy = true;
        ui.post(() -> {
            askEdit.setText(query);
            log("Watch Q#" + qid + ": " + query);
            setStatus("LLM через LTE…");
        });
        try {
            if (!ensureCellular(8000)) {
                throw new Exception("нет мобильного интернета для LLM");
            }
            String answer = askAi(query);
            if (TextUtils.isEmpty(answer)) throw new Exception("пустой ответ модели");
            String safe = sanitizeForWatch(answer);
            softApPostAnswer(safe);
            lastSoftApQid = qid; // mark done only after POST OK
            ui.post(() -> {
                answerText.setText(safe);
                setStatus("Ответ на часы OK");
                log("A: " + truncate(safe, 200));
            });
        } catch (Exception e) {
            ui.post(() -> {
                setStatus("LLM err — повтор");
                answerText.setText("Ошибка: " + e.getMessage());
                log("E: " + e.getMessage());
            });
            // do NOT set lastSoftApQid — retry next poll
        } finally {
            softApBusy = false;
        }
    }

    private void askFromPhoneUi() {
        String q = askEdit.getText() != null ? askEdit.getText().toString().trim() : "";
        if (q.isEmpty()) {
            toast("Введите вопрос");
            return;
        }
        setStatus(softApMode ? "LLM через LTE…" : "Спрашиваем…");
        net.execute(() -> {
            try {
                if (softApMode && !ensureCellular(8000)) {
                    throw new Exception("нет мобильного интернета для LLM");
                }
                String answer = askAi(q);
                if (TextUtils.isEmpty(answer)) throw new Exception("пустой ответ");
                String safe = sanitizeForWatch(answer);
                if (softApMode) {
                    findWatchSoftApNetwork();
                    softApPostAnswer(safe);
                    try { softApPostAskMirror(q); } catch (Exception ignored) {}
                } else if (connected && notifyReady) {
                    sendAnswerChunks(safe);
                }
                ui.post(() -> {
                    answerText.setText(safe);
                    setStatus(softApMode ? "Ответ + SoftAP" : (connected ? "Ответ + BLE" : "Ответ"));
                    log("A: " + truncate(safe, 200));
                });
            } catch (Exception e) {
                ui.post(() -> {
                    setStatus("Ошибка AI");
                    answerText.setText("Ошибка: " + e.getMessage());
                    log("E: " + e.getMessage());
                });
            }
        });
    }

    private String softApGet(String urlStr) throws Exception {
        URL u = new URL(urlStr);
        Network n = findWatchSoftApNetwork();
        HttpURLConnection c = n != null
                ? (HttpURLConnection) n.openConnection(u)
                : (HttpURLConnection) u.openConnection();
        c.setConnectTimeout(4000);
        c.setReadTimeout(6000);
        c.setRequestProperty("Accept", "application/json");
        int code = c.getResponseCode();
        InputStream is = code >= 200 && code < 300 ? c.getInputStream() : c.getErrorStream();
        String body = readStream(is);
        if (code < 200 || code >= 300) throw new Exception("HTTP " + code);
        return body;
    }

    private void softApPostAnswer(String answer) throws Exception {
        softApPostForm(SOFTAP_BASE + "/api/ai/answer", "answer", answer);
    }

    private void softApPostAskMirror(String q) throws Exception {
        softApPostForm(SOFTAP_BASE + "/api/ai/ask_phone", "q", q);
    }

    private void softApPostForm(String urlStr, String key, String value) throws Exception {
        byte[] body = (key + "=" + URLEncoder.encode(value, "UTF-8")).getBytes(StandardCharsets.UTF_8);
        URL u = new URL(urlStr);
        Network n = findWatchSoftApNetwork();
        HttpURLConnection c = n != null
                ? (HttpURLConnection) n.openConnection(u)
                : (HttpURLConnection) u.openConnection();
        c.setConnectTimeout(5000);
        c.setReadTimeout(10000);
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8");
        try (OutputStream os = c.getOutputStream()) {
            os.write(body);
        }
        int code = c.getResponseCode();
        if (code < 200 || code >= 300) throw new Exception("POST HTTP " + code);
    }

    private void stopSoftApMode() {
        softApMode = false;
        softApBusy = false;
        ui.removeCallbacks(softApPollRunnable);
        ConnectivityManager cm = cm();
        if (cm != null && softApCb != null) {
            try { cm.unregisterNetworkCallback(softApCb); } catch (Exception ignored) {}
            softApCb = null;
        }
        softApNetwork = null;
    }

    private void disconnectBleOnly() {
        stopScan();
        connected = false;
        notifyReady = false;
        if (gatt != null) {
            try { gatt.disconnect(); } catch (Exception ignored) {}
            try { gatt.close(); } catch (Exception ignored) {}
            gatt = null;
        }
        rxChar = null;
        txChar = null;
        synchronized (qAcc) { qAcc.setLength(0); }
    }

    private void startConnectFlow() {
        stopSoftApMode();
        userWantsBleLink = true;
        ui.removeCallbacks(reconnectRunnable);
        reconnectScheduled = false;
        if (!ensurePermissions()) return;
        if (btAdapter == null || !btAdapter.isEnabled()) {
            toast("Включите Bluetooth");
            setStatus("Статус: BT выключен");
            scheduleBleReconnect(5000);
            return;
        }
        disconnectBleOnly();
        tryConnectKnownOrScan();
    }

    private boolean ensurePermissions() {
        List<String> need = new ArrayList<>();
        if (Build.VERSION.SDK_INT >= 31) {
            if (ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_SCAN) != PackageManager.PERMISSION_GRANTED)
                need.add(Manifest.permission.BLUETOOTH_SCAN);
            if (ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED)
                need.add(Manifest.permission.BLUETOOTH_CONNECT);
        } else {
            if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED)
                need.add(Manifest.permission.ACCESS_FINE_LOCATION);
        }
        if (need.isEmpty()) return true;
        ActivityCompat.requestPermissions(this, need.toArray(new String[0]), REQ_PERMS);
        toast("Разрешите Bluetooth / геолокацию для BLE");
        return false;
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, @NonNull String[] permissions, @NonNull int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_PERMS) {
            boolean ok = true;
            for (int r : grantResults) if (r != PackageManager.PERMISSION_GRANTED) ok = false;
            if (ok) startConnectFlow();
            else setStatus("Статус: нет разрешений");
        }
    }

    @SuppressLint("MissingPermission")
    private void startScan() {
        scanner = btAdapter.getBluetoothLeScanner();
        if (scanner == null) {
            setStatus("Статус: нет BLE сканера");
            return;
        }
        setStatus("Статус: поиск CGB-AI…");
        log("Сканирование BLE…");
        scanning = true;
        ScanFilter filter = new ScanFilter.Builder()
                .setDeviceName(ADV_NAME)
                .build();
        List<ScanFilter> filters = new ArrayList<>();
        filters.add(filter);
        // Also filter by NUS UUID (some stacks omit name in adv)
        filters.add(new ScanFilter.Builder()
                .setServiceUuid(new ParcelUuid(NUS_SERVICE))
                .build());
        ScanSettings settings = new ScanSettings.Builder()
                .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
                .build();
        scanner.startScan(filters, settings, scanCb);
        ui.postDelayed(() -> {
            if (scanning) {
                stopScan();
                if (!connected) {
                    setStatus("Статус: часы не найдены");
                    log("Таймаут. Откройте AI на часах (CGB-AI).");
                    if (userWantsBleLink) scheduleBleReconnect(RECONNECT_DELAY_MS);
                }
            }
        }, 15000);
    }

    @SuppressLint("MissingPermission")
    private void stopScan() {
        if (scanner != null && scanning) {
            try { scanner.stopScan(scanCb); } catch (Exception ignored) {}
        }
        scanning = false;
    }

    private final ScanCallback scanCb = new ScanCallback() {
        @SuppressLint("MissingPermission")
        @Override
        public void onScanResult(int callbackType, ScanResult result) {
            BluetoothDevice dev = result.getDevice();
            String name = result.getScanRecord() != null ? result.getScanRecord().getDeviceName() : null;
            if (name == null) name = dev.getName();
            boolean match = ADV_NAME.equals(name);
            if (!match && result.getScanRecord() != null && result.getScanRecord().getServiceUuids() != null) {
                for (ParcelUuid u : result.getScanRecord().getServiceUuids()) {
                    if (NUS_SERVICE.equals(u.getUuid())) { match = true; break; }
                }
            }
            if (!match) return;
            stopScan();
            lastBleAddr = dev.getAddress();
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(KEY_LAST_ADDR, lastBleAddr).apply();
            log("Найдено: " + (name != null ? name : "?") + " " + lastBleAddr);
            setStatus("Статус: подключение…");
            if (gatt != null) {
                try { gatt.close(); } catch (Exception ignored) {}
                gatt = null;
            }
            gatt = dev.connectGatt(MainActivity.this, false, gattCb, BluetoothDevice.TRANSPORT_LE);
        }

        @Override
        public void onScanFailed(int errorCode) {
            scanning = false;
            setStatus("Статус: ошибка скана " + errorCode);
            if (userWantsBleLink) scheduleBleReconnect(RECONNECT_DELAY_MS);
        }
    };

    private final BluetoothGattCallback gattCb = new BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        @Override
        public void onConnectionStateChange(BluetoothGatt g, int status, int newState) {
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                connected = true;
                notifyReady = false;
                reconnectScheduled = false;
                ui.removeCallbacks(reconnectRunnable);
                if (g != null && g.getDevice() != null) {
                    lastBleAddr = g.getDevice().getAddress();
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(KEY_LAST_ADDR, lastBleAddr).apply();
                }
                ui.post(() -> setStatus("GATT…"));
                ui.postDelayed(() -> {
                    if (gatt == g) g.discoverServices();
                }, 200);
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                connected = false;
                notifyReady = false;
                rxChar = null;
                txChar = null;
                ui.post(() -> setStatus(userWantsBleLink ? "Переподключение…" : "Отключено"));
                log("Отключено" + (userWantsBleLink ? " → авто" : ""));
                if (userWantsBleLink && !softApMode) {
                    scheduleBleReconnect(RECONNECT_DELAY_MS);
                }
            }
        }

        @SuppressLint("MissingPermission")
        @Override
        public void onServicesDiscovered(BluetoothGatt g, int status) {
            if (status != BluetoothGatt.GATT_SUCCESS) {
                ui.post(() -> setStatus("Discover fail " + status));
                return;
            }
            BluetoothGattService svc = g.getService(NUS_SERVICE);
            if (svc == null) {
                ui.post(() -> {
                    setStatus("Нет NUS");
                    log("Сервис NUS не найден");
                });
                return;
            }
            txChar = svc.getCharacteristic(NUS_TX);
            rxChar = svc.getCharacteristic(NUS_RX);
            if (txChar == null || rxChar == null) {
                ui.post(() -> setStatus("Нет TX/RX"));
                return;
            }
            // CRITICAL: enable local notify + write CCCD BEFORE requestMtu
            // (Android GATT is single-flight; MTU first often drops CCCD write → no Q:)
            boolean ok = g.setCharacteristicNotification(txChar, true);
            log("setCharacteristicNotification=" + ok);
            BluetoothGattDescriptor cccd = txChar.getDescriptor(CCCD);
            if (cccd == null) {
                // Some stacks expose 2902 without full UUID match — scan descriptors
                for (BluetoothGattDescriptor d : txChar.getDescriptors()) {
                    if (d != null && d.getUuid() != null
                            && d.getUuid().toString().toLowerCase().contains("2902")) {
                        cccd = d;
                        break;
                    }
                }
            }
            if (cccd == null) {
                ui.post(() -> setStatus("Нет CCCD"));
                log("CCCD 0x2902 missing on TX");
                return;
            }
            cccd.setValue(BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE);
            boolean w = g.writeDescriptor(cccd);
            log("CCCD write started=" + w);
            ui.post(() -> setStatus("Подписка notify…"));
        }

        @SuppressLint("MissingPermission")
        @Override
        public void onDescriptorWrite(BluetoothGatt g, BluetoothGattDescriptor descriptor, int status) {
            if (descriptor == null) return;
            UUID u = descriptor.getUuid();
            boolean isCccd = CCCD.equals(u)
                    || (u != null && u.toString().toLowerCase().contains("2902"));
            if (!isCccd) return;
            if (status != BluetoothGatt.GATT_SUCCESS) {
                ui.post(() -> setStatus("CCCD fail " + status));
                log("CCCD status=" + status);
                return;
            }
            notifyReady = true;
            log("CCCD OK — notifications enabled");
            // MTU after CCCD so Q: subscription stays intact
            g.requestMtu(247);
            ui.post(() -> {
                setStatus("BT OK — жду Q:");
                log("Готово. Отправьте вопрос с часов.");
            });
        }

        // Android 13+ delivers notifies here; old callback may never fire on Xiaomi.
        @Override
        public void onCharacteristicChanged(@NonNull BluetoothGatt g,
                                            @NonNull BluetoothGattCharacteristic characteristic,
                                            @NonNull byte[] value) {
            onWatchNotify(characteristic.getUuid(), value);
        }

        @Override
        @Deprecated
        public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic characteristic) {
            if (Build.VERSION.SDK_INT >= 33) return; // handled by new overload
            byte[] v = characteristic != null ? characteristic.getValue() : null;
            if (v == null || characteristic == null) return;
            onWatchNotify(characteristic.getUuid(), v);
        }

        @Override
        public void onCharacteristicWrite(BluetoothGatt g, BluetoothGattCharacteristic characteristic, int status) {
            lastWriteStatus.set(status);
            CountDownLatch l = writeLatch;
            if (l != null) l.countDown();
        }

        @Override
        public void onMtuChanged(BluetoothGatt g, int mtu, int status) {
            ui.post(() -> log("MTU=" + mtu + " st=" + status));
        }
    };

    private void onWatchNotify(UUID uuid, byte[] value) {
        if (uuid == null || !NUS_TX.equals(uuid)) return;
        if (value == null || value.length == 0) return;
        String chunk = new String(value, StandardCharsets.UTF_8);
        log("TX<<" + truncate(chunk.replace("\n", "\\n"), 80));
        synchronized (qAcc) {
            qAcc.append(chunk);
            int nl;
            while ((nl = indexOfNl(qAcc)) >= 0) {
                String line = qAcc.substring(0, nl).replace("\r", "");
                qAcc.delete(0, nl + 1);
                if (line.startsWith("Q:")) {
                    String q = line.substring(2).trim();
                    ui.post(() -> {
                        log("Q: " + q);
                        setStatus("Спрашиваю AI…");
                    });
                    handleQuestion(q);
                }
            }
        }
    }

    private static int indexOfNl(StringBuilder sb) {
        for (int i = 0; i < sb.length(); i++) if (sb.charAt(i) == '\n') return i;
        return -1;
    }

    private void handleQuestion(String query) {
        net.execute(() -> {
            String answer = null;
            Exception last = null;
            // One retry — covers brief Wi‑Fi DNS blips after BLE reconnect.
            for (int attempt = 1; attempt <= 2; attempt++) {
                final int a = attempt;
                try {
                    ui.post(() -> setStatus(a == 1 ? "Спрашиваю AI…" : "Повтор AI…"));
                    answer = askAi(query);
                    if (!TextUtils.isEmpty(answer)) break;
                    last = new Exception("пустой ответ");
                } catch (Exception e) {
                    last = e;
                    final String em = e.getMessage();
                    ui.post(() -> log("ask try" + a + ": " + em));
                    try { Thread.sleep(700); } catch (InterruptedException ie) {
                        Thread.currentThread().interrupt();
                        break;
                    }
                }
            }
            try {
                if (TextUtils.isEmpty(answer)) {
                    String msg = last != null && last.getMessage() != null
                            ? last.getMessage() : "нет ответа";
                    // Short clear RU for the watch face
                    String watchErr = friendlyRuErr(msg);
                    sendLine("E:" + sanitizeErr(watchErr) + "\n");
                    ui.post(() -> {
                        setStatus("Нет ответа");
                        answerText.setText("Ошибка: " + msg);
                        log("E: " + msg);
                    });
                    return;
                }
                String safe = sanitizeForWatch(answer);
                ui.post(() -> answerText.setText(safe));
                sendAnswerChunks(safe);
                ui.post(() -> {
                    setStatus("BT OK — ответ отправлен");
                    log("A: " + truncate(safe, 200));
                });
            } catch (Exception e) {
                String msg = e.getMessage() != null ? e.getMessage() : "ошибка BLE";
                try { sendLine("E:" + sanitizeErr(friendlyRuErr(msg)) + "\n"); } catch (Exception ignored) {}
                ui.post(() -> {
                    setStatus("Ошибка AI");
                    answerText.setText("Ошибка: " + msg);
                    log("E: " + msg);
                });
            }
        });
    }

    /** Compact Russian errors for the watch (≤ ~80 chars). */
    private static String friendlyRuErr(String raw) {
        if (raw == null || raw.isEmpty()) return "нет ответа — проверьте интернет";
        String s = raw.toLowerCase(Locale.ROOT);
        if (s.contains("cellular") || s.contains("lte") || s.contains("internet")
                || s.contains("unable to resolve") || s.contains("failed to connect")
                || s.contains("timeout") || s.contains("enotfound") || s.contains("econn")) {
            return "нет интернета на телефоне";
        }
        if (s.contains("модель не ответила")) return "модель не ответила — Wi‑Fi/LTE";
        if (s.contains("нет ble") || s.contains("write")) return "сбой BLE — подождите";
        String cut = raw.replace('\n', ' ').trim();
        return cut.length() > 90 ? cut.substring(0, 90) : cut;
    }

    /** Strip BOM / combining accents / fancy punctuation — never NFKD (breaks Й/Ё). */
    private static String sanitizeForWatch(String in) {
        if (in == null) return "";
        String s = in;
        if (s.startsWith("\uFEFF")) s = s.substring(1);
        // NFC only — compose where possible without splitting Cyrillic letters
        s = Normalizer.normalize(s, Normalizer.Form.NFC);
        StringBuilder out = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); ) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            if (cp >= 0x0300 && cp <= 0x036F) continue; // combining (Wikipedia stress marks)
            if (cp == 0x2013 || cp == 0x2014) { out.append('-'); continue; }
            if (cp == 0x2018 || cp == 0x2019 || cp == 0x201A) { out.append('\''); continue; }
            if (cp == 0x201C || cp == 0x201D || cp == 0x201E) { out.append('"'); continue; }
            if (cp == 0x00A0 || cp == 0x202F) { out.append(' '); continue; }
            if (cp == 0x2026) { out.append("..."); continue; }
            if (cp > 0xFFFF) continue; // emoji — no glyphs on watch
            out.appendCodePoint(cp);
        }
        return out.toString().trim();
    }

    private String askAi(String query) throws Exception {
        String q = normalizeQuery(query);
        String topic = stripRuQuestionNoise(q);

        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        String key = sp.getString(KEY_OPENAI, "");

        // 0) Local math (no network) — works for short classroom calc
        try {
            String math = tryLocalMath(q);
            if (!TextUtils.isEmpty(math)) {
                ui.post(() -> log("math local"));
                return math;
            }
        } catch (Exception e) {
            ui.post(() -> log("math: " + e.getMessage()));
        }

        // 1) Neural net first — primary path for short / typo RU asks
        if (key != null && key.startsWith("sk-")) {
            try {
                String oai = askOpenAi(q, key);
                if (!TextUtils.isEmpty(oai)) {
                    ui.post(() -> log("openai"));
                    return oai;
                }
            } catch (Exception e) {
                ui.post(() -> log("OpenAI: " + e.getMessage()));
            }
        }
        try {
            String llm = askPollinations(q);
            if (!TextUtils.isEmpty(llm)) {
                ui.post(() -> log("pollinations LLM"));
                return llm;
            }
        } catch (Exception e) {
            ui.post(() -> log("LLM: " + e.getMessage()));
        }

        // 2) Wikipedia / DDG fallbacks (fuzzy titles for short typos)
        String wikiQ = topic.isEmpty() ? q : topic;
        try {
            String wiki = askWikipediaFuzzy("ru", wikiQ, 700);
            if (!TextUtils.isEmpty(wiki) && !looksLikeBiography(wiki)) {
                ui.post(() -> log("wiki fuzzy"));
                return wiki;
            }
        } catch (Exception e) {
            ui.post(() -> log("WikiF: " + e.getMessage()));
        }
        if (looksLikeFormulaOrTheorem(q) || looksLikeFormulaOrTheorem(wikiQ)) {
            try {
                String fact = askWikipediaFormula(wikiQ.isEmpty() ? q : wikiQ);
                if (!TextUtils.isEmpty(fact)) {
                    ui.post(() -> log("wiki formula"));
                    return fact;
                }
            } catch (Exception e) {
                ui.post(() -> log("wikiF: " + e.getMessage()));
            }
        }
        try {
            String ddg = askDuckDuckGo(q);
            if (!TextUtils.isEmpty(ddg) && !looksLikeBiography(ddg)) {
                ui.post(() -> log("ddg"));
                return ddg;
            }
        } catch (Exception e) {
            ui.post(() -> log("DDG: " + e.getMessage()));
        }
        if (wikiQ.length() < 48) {
            try {
                String wiki2 = askWikipediaFuzzy("ru", "что такое " + wikiQ, 700);
                if (!TextUtils.isEmpty(wiki2) && !looksLikeBiography(wiki2)) return wiki2;
            } catch (Exception e) {
                ui.post(() -> log("Wiki2: " + e.getMessage()));
            }
        }

        throw new Exception("модель не ответила — проверьте Wi‑Fi/LTE");
    }

    /** Trim / collapse spaces; keep Cyrillic typos as-is for fuzzy wiki. */
    private static String normalizeQuery(String query) {
        if (query == null) return "";
        String s = query.trim().replace('\u00A0', ' ');
        s = s.replace('ё', 'е').replace('Ё', 'Е');
        s = s.replaceAll("[\\?\\!\\.,:;]+$", "");
        s = s.replaceAll("\\s+", " ");
        return s.trim();
    }

    /** Drop common RU question wrappers so short topics match wiki titles. */
    private static String stripRuQuestionNoise(String q) {
        if (q == null) return "";
        String s = q.toLowerCase(new Locale("ru"));
        String[] prefixes = {
                "что такое ", "что это ", "кто такой ", "кто такая ",
                "объясни ", "расскажи ", "скажи ", "помоги ",
                "как работает ", "как решить ", "что значит ", "определение "
        };
        for (String p : prefixes) {
            if (s.startsWith(p) && s.length() > p.length() + 2) {
                return q.substring(p.length()).trim();
            }
        }
        return q;
    }

    private static int titleScore(String query, String title) {
        if (query == null || title == null) return 0;
        Locale ru = new Locale("ru");
        String a = query.toLowerCase(ru).trim();
        String b = title.toLowerCase(ru).trim();
        if (a.isEmpty() || b.isEmpty()) return 0;
        if (b.equals(a)) return 100;
        if (b.contains(a) || a.contains(b)) return 80;
        int hit = 0;
        for (String w : a.split(" ")) {
            if (w.length() > 2 && b.contains(w)) hit++;
        }
        // Edit-distance bonus for short / typo classroom tokens (incl. multiword first token)
        String aTok = a.contains(" ") ? a.split(" ")[0] : a;
        String bTok = b.contains(" ") ? b.split(" ")[0] : b;
        if (aTok.length() >= 4 && bTok.length() >= 4) {
            int d = levenshtein(aTok, bTok);
            if (d <= 1) return Math.max(hit * 18, 85);
            if (d <= 2) return Math.max(hit * 18, 70);
            if (d <= 3 && aTok.length() >= 6) return Math.max(hit * 18, 45);
        }
        if (!a.contains(" ") && !b.contains(" ") && a.length() >= 4 && b.length() >= 4) {
            int d = levenshtein(a, b);
            if (d <= 2) return 75 - d * 10;
            if (d <= 3) return 40;
        }
        return hit * 18;
    }

    private static int levenshtein(String a, String b) {
        int n = a.length(), m = b.length();
        int[] prev = new int[m + 1];
        int[] cur = new int[m + 1];
        for (int j = 0; j <= m; j++) prev[j] = j;
        for (int i = 1; i <= n; i++) {
            cur[0] = i;
            for (int j = 1; j <= m; j++) {
                int cost = a.charAt(i - 1) == b.charAt(j - 1) ? 0 : 1;
                cur[j] = Math.min(Math.min(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
            }
            int[] tmp = prev; prev = cur; cur = tmp;
        }
        return prev[m];
    }

    /** OpenSearch + extract; tolerant of short / typo-ish RU classroom topics. */
    private String askWikipediaFuzzy(String lang, String query, int exchars) throws Exception {
        String openUrl = "https://" + lang + ".wikipedia.org/w/api.php"
                + "?action=opensearch&search=" + URLEncoder.encode(query, "UTF-8")
                + "&limit=8&namespace=0&format=json";
        String openBody = httpGet(openUrl);
        JSONArray arr = new JSONArray(openBody);
        if (arr.length() < 2) return null;
        JSONArray titles = arr.getJSONArray(1);
        if (titles.length() == 0) {
            // fallback classic generator search
            return askWikipediaSearchExtract(lang, query, exchars, true);
        }
        List<String> ranked = new ArrayList<>();
        for (int i = 0; i < titles.length(); i++) {
            ranked.add(titles.getString(i));
        }
        ranked.sort((x, y) -> Integer.compare(titleScore(query, y), titleScore(query, x)));
        for (int i = 0; i < Math.min(5, ranked.size()); i++) {
            String title = ranked.get(i);
            String extract = fetchWikiExtract(lang, title, exchars, true);
            if (!TextUtils.isEmpty(extract)) {
                if (looksLikeBiography(extract) && !looksLikeFormulaOrTheorem(query)) {
                    continue;
                }
                return title + ": " + extract;
            }
        }
        return askWikipediaSearchExtract(lang, query, exchars, true);
    }

    private String fetchWikiExtract(String lang, String title, int exchars, boolean introOnly) throws Exception {
        String url = "https://" + lang + ".wikipedia.org/w/api.php"
                + "?action=query&prop=extracts"
                + (introOnly ? "&exintro=1" : "")
                + "&explaintext=1&exchars=" + exchars
                + "&titles=" + URLEncoder.encode(title, "UTF-8")
                + "&format=json&redirects=1&utf8=1";
        String body = httpGet(url);
        JSONObject jo = new JSONObject(body);
        JSONObject queryObj = jo.optJSONObject("query");
        if (queryObj == null) return null;
        JSONObject pages = queryObj.optJSONObject("pages");
        if (pages == null || pages.length() == 0) return null;
        JSONArray names = pages.names();
        if (names == null || names.length() == 0) return null;
        JSONObject page = pages.optJSONObject(names.getString(0));
        if (page == null) return null;
        String extract = page.optString("extract", "").trim();
        return extract.isEmpty() ? null : extract;
    }

    private static boolean looksLikeFormulaOrTheorem(String q) {
        if (q == null) return false;
        String s = q.toLowerCase(Locale.ROOT);
        return s.contains("теорем") || s.contains("формул") || s.contains("уравнен")
                || s.contains("закон ") || s.contains("правило") || s.contains("тождеств")
                || s.contains("theorem") || s.contains("formula") || s.contains("vieta")
                || s.contains("виет");
    }

    private static boolean looksLikeBiography(String text) {
        if (text == null) return false;
        String s = text.toLowerCase(Locale.ROOT);
        int hits = 0;
        if (s.contains("родил")) hits++;
        if (s.contains("родился") || s.contains("родилась")) hits++;
        if (s.contains("биограф")) hits++;
        if (s.contains("французск") && s.contains("математ")) hits++;
        if (Pattern.compile("\\b(15|16|17|18|19)\\d{2}\\b.*\\b(15|16|17|18|19)\\d{2}\\b").matcher(s).find()) hits++;
        // Pure biography without formulas
        boolean hasFormula = s.contains("=") || s.contains("сумм") || s.contains("произведен")
                || s.contains("корень") || s.contains("коэффициент");
        return hits >= 2 && !hasFormula;
    }

    /** Evaluate simple arithmetic expressions locally (no network). */
    private String tryLocalMath(String query) throws Exception {
        if (query == null) return null;
        String s = query.trim().toLowerCase(Locale.ROOT);
        s = s.replace('\u00d7', '*').replace('\u00f7', '/').replace('\u2212', '-');
        s = s.replace("сколько будет", " ").replace("чему равно", " ")
                .replace("посчитай", " ").replace("вычисли", " ");
        s = s.replace("=", " ").replace("?", " ").replace("!", " ");
        s = s.replaceAll("\\s+", "");
        if (s.isEmpty()) return null;
        // Must look like an expression, not a word
        if (!s.matches("[0-9.+\\-*/()]+")) return null;
        if (!s.matches(".*[0-9].*") || !s.matches(".*[+\\-*/].*")) {
            // bare number only — skip
            if (s.matches("[0-9.]+")) return null;
            if (!s.matches(".*[+\\-*/].*")) return null;
        }
        double v = evalExpr(s);
        if (Double.isNaN(v) || Double.isInfinite(v)) return null;
        String out;
        if (Math.abs(v - Math.rint(v)) < 1e-9) out = String.valueOf((long) Math.rint(v));
        else out = String.format(Locale.US, "%.6g", v);
        return query.trim() + " = " + out;
    }

    // Recursive-descent: expr = term ([+-] term)* ; term = factor ([*/] factor)* ; factor = number | (expr) | +/- factor
    private int mathPos;
    private String mathSrc;

    private double evalExpr(String src) throws Exception {
        mathSrc = src;
        mathPos = 0;
        double v = parseExpr();
        if (mathPos != mathSrc.length()) throw new Exception("bad expr");
        return v;
    }

    private double parseExpr() throws Exception {
        double v = parseTerm();
        while (mathPos < mathSrc.length()) {
            char c = mathSrc.charAt(mathPos);
            if (c == '+') { mathPos++; v += parseTerm(); }
            else if (c == '-') { mathPos++; v -= parseTerm(); }
            else break;
        }
        return v;
    }

    private double parseTerm() throws Exception {
        double v = parseFactor();
        while (mathPos < mathSrc.length()) {
            char c = mathSrc.charAt(mathPos);
            if (c == '*') { mathPos++; v *= parseFactor(); }
            else if (c == '/') { mathPos++; v /= parseFactor(); }
            else break;
        }
        return v;
    }

    private double parseFactor() throws Exception {
        if (mathPos >= mathSrc.length()) throw new Exception("eof");
        char c = mathSrc.charAt(mathPos);
        if (c == '+') { mathPos++; return parseFactor(); }
        if (c == '-') { mathPos++; return -parseFactor(); }
        if (c == '(') {
            mathPos++;
            double v = parseExpr();
            if (mathPos >= mathSrc.length() || mathSrc.charAt(mathPos) != ')') throw new Exception(")");
            mathPos++;
            return v;
        }
        int start = mathPos;
        while (mathPos < mathSrc.length()) {
            char d = mathSrc.charAt(mathPos);
            if ((d >= '0' && d <= '9') || d == '.') mathPos++;
            else break;
        }
        if (start == mathPos) throw new Exception("num");
        return Double.parseDouble(mathSrc.substring(start, mathPos));
    }

    /** Free text LLM via pollinations.ai (no API key). BLE AI path. */
    private String askPollinations(String query) throws Exception {
        String prompt = "Ты помощник для часов. Ответь кратко и ясно по-русски (1–4 коротких предложения). "
                + "Понимай опечатки и сокращения, исправляй молча. Не используй markdown, списки, латиницу "
                + "без нужды. Если вопрос неясен — дай самый вероятный краткий ответ. Вопрос: "
                + query;
        // Prefer OpenAI-compatible POST (more reliable than huge GET URLs with Cyrillic)
        try {
            String post = askPollinationsPost(prompt);
            if (!TextUtils.isEmpty(post)) return cleanupLlm(post);
        } catch (Exception e) {
            ui.post(() -> log("LLM POST: " + e.getMessage()));
        }
        String url = "https://text.pollinations.ai/" + URLEncoder.encode(prompt, "UTF-8");
        URL u = new URL(url);
        HttpURLConnection c = openAiHttp(u);
        c.setConnectTimeout(12000);
        c.setReadTimeout(40000);
        c.setRequestProperty("User-Agent", "CgbAiBtBridge/1.6.3 (Android; BLE)");
        c.setRequestProperty("Accept", "text/plain");
        int code = c.getResponseCode();
        InputStream is = code >= 200 && code < 300 ? c.getInputStream() : c.getErrorStream();
        String body = readStream(is);
        if (code == 402 || code == 429) return null;
        if (code < 200 || code >= 300) throw new Exception("LLM HTTP " + code);
        return cleanupLlm(body);
    }

    private String askPollinationsPost(String prompt) throws Exception {
        URL u = new URL("https://text.pollinations.ai/openai");
        HttpURLConnection c = openAiHttp(u);
        c.setConnectTimeout(12000);
        c.setReadTimeout(40000);
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/json; charset=UTF-8");
        c.setRequestProperty("Accept", "application/json, text/plain");
        c.setRequestProperty("User-Agent", "CgbAiBtBridge/1.6.3");
        JSONObject req = new JSONObject();
        req.put("model", "openai");
        JSONArray messages = new JSONArray();
        messages.put(new JSONObject().put("role", "user").put("content", prompt));
        req.put("messages", messages);
        byte[] payload = req.toString().getBytes(StandardCharsets.UTF_8);
        try (OutputStream os = c.getOutputStream()) {
            os.write(payload);
        }
        int code = c.getResponseCode();
        InputStream is = code >= 200 && code < 300 ? c.getInputStream() : c.getErrorStream();
        String resp = readStream(is);
        if (code == 402 || code == 429) return null;
        if (code < 200 || code >= 300) throw new Exception("LLM POST HTTP " + code);
        if (resp == null || resp.isEmpty()) return null;
        // JSON chat completion or plain text
        String trim = resp.trim();
        if (trim.startsWith("{")) {
            JSONObject jo = new JSONObject(trim);
            JSONArray choices = jo.optJSONArray("choices");
            if (choices != null && choices.length() > 0) {
                JSONObject msg = choices.getJSONObject(0).optJSONObject("message");
                if (msg != null) return msg.optString("content", "").trim();
            }
            return null;
        }
        return trim;
    }

    private static String cleanupLlm(String body) {
        if (body == null) return null;
        body = body.trim();
        if (body.length() < 1) return null;
        body = body.replace("\\(", "").replace("\\)", "").replace("\\[", "").replace("\\]", "");
        body = body.replaceAll("\\\\frac\\s*\\{([^}]*)\\}\\s*\\{([^}]*)\\}", "($1)/($2)");
        body = body.replace("\\times", "*").replace("\\cdot", "*").replace("\\ne", "!=");
        if (body.length() > 900) body = body.substring(0, 900);
        return body;
    }

    /** Wikipedia tuned for formulas/theorems — longer extract, skip bio pages. */
    private String askWikipediaFormula(String query) throws Exception {
        String q = query.trim();
        String low = q.toLowerCase(Locale.ROOT);
        // Prefer "формулы Виета" over biography of François Viète
        if (low.contains("виет") && !low.contains("формул")) {
            q = "Формулы Виета";
        } else if (low.contains("теорем") && !low.contains("формул")) {
            // keep as-is; search usually finds the theorem page
        }
        String raw = askWikipediaSearchExtract("ru", q, 900, false);
        if (raw == null) raw = askWikipediaSearchExtract("en", q, 900, false);
        if (raw == null) return null;
        if (looksLikeBiography(raw)) {
            // retry with формулы prefix
            String retry = askWikipediaSearchExtract("ru", "формулы " + query, 900, false);
            if (retry != null && !looksLikeBiography(retry)) raw = retry;
            else return null;
        }
        return trimToFormulaCore(raw);
    }

    private static String trimToFormulaCore(String text) {
        if (text == null) return null;
        // Drop trailing biography paragraphs if present after blank line
        String[] parts = text.split("\\n\\n+");
        StringBuilder keep = new StringBuilder();
        for (String p : parts) {
            if (looksLikeBiography(p) && keep.length() > 40) continue;
            if (keep.length() > 0) keep.append('\n');
            keep.append(p.trim());
            if (keep.length() > 550) break;
        }
        String out = keep.toString().trim();
        return out.isEmpty() ? text : out;
    }

    /**
     * MediaWiki Action API: generator=search + extracts.
     */
    private String askWikipediaSearchExtract(String lang, String query, int exchars, boolean introOnly) throws Exception {
        String url = "https://" + lang + ".wikipedia.org/w/api.php"
                + "?action=query&generator=search"
                + "&gsrsearch=" + URLEncoder.encode(query, "UTF-8")
                + "&gsrlimit=1&prop=extracts"
                + (introOnly ? "&exintro=1" : "")
                + "&explaintext=1&exchars=" + exchars
                + "&format=json&redirects=1&utf8=1";
        String body = httpGet(url);
        JSONObject jo = new JSONObject(body);
        JSONObject queryObj = jo.optJSONObject("query");
        if (queryObj == null) return null;
        JSONObject pages = queryObj.optJSONObject("pages");
        if (pages == null || pages.length() == 0) return null;
        JSONArray names = pages.names();
        if (names == null || names.length() == 0) return null;
        JSONObject page = pages.optJSONObject(names.getString(0));
        if (page == null) return null;
        String title = page.optString("title", "").trim();
        String extract = page.optString("extract", "").trim();
        if (extract.isEmpty()) return null;
        // Skip clearly biographical person pages when asking for theorems
        String tLow = title.toLowerCase(Locale.ROOT);
        if (looksLikeFormulaOrTheorem(query) && (title.contains(",") || tLow.startsWith("виет,") || tLow.contains(" viète"))) {
            return null;
        }
        if (!title.isEmpty()) return title + ": " + extract;
        return extract;
    }

    private String askDuckDuckGo(String query) throws Exception {
        // Instant Answer is often empty for RU; keep as soft fallback only.
        String url = "https://api.duckduckgo.com/?q=" + URLEncoder.encode(query, "UTF-8")
                + "&format=json&no_html=1&skip_disambig=1";
        String body = httpGetAllowEmpty(url);
        if (body == null || body.isEmpty() || body.equals("{}")) return null;
        JSONObject jo = new JSONObject(body);
        String answer = jo.optString("Answer", "").trim();
        if (!answer.isEmpty()) return answer;
        String abs = jo.optString("AbstractText", "").trim();
        String head = jo.optString("Heading", "").trim();
        if (!abs.isEmpty()) return head.isEmpty() ? abs : (head + ": " + abs);
        JSONArray related = jo.optJSONArray("RelatedTopics");
        if (related != null && related.length() > 0) {
            JSONObject first = related.optJSONObject(0);
            if (first != null) {
                String t = first.optString("Text", "").trim();
                if (!t.isEmpty()) return t;
            }
        }
        return null;
    }

    /**
     * Internet HTTPS for LLM/wiki.
     * SoftAP AI is retired — SoftAP mode still forces cellular (Notes Wi‑Fi has no upstream).
     * BLE AI must use the phone's normal internet (Wi‑Fi or LTE). Never force cellular for BLE:
     * a half-bound LTE handle with no data made every ask fail instantly →
     * "модель не ответила" on the watch.
     */
    private HttpURLConnection openAiHttp(URL u) throws Exception {
        if (softApMode) {
            if (!ensureCellular(5000) || cellularNetwork == null) {
                throw new Exception("нет cellular для HTTPS");
            }
            return (HttpURLConnection) cellularNetwork.openConnection(u);
        }
        Network net = pickInternetNetwork();
        if (net != null) return (HttpURLConnection) net.openConnection(u);
        return (HttpURLConnection) u.openConnection();
    }

    /** Prefer validated default/Wi‑Fi; fall back to any internet-capable network. */
    @Nullable
    private Network pickInternetNetwork() {
        ConnectivityManager cm = cm();
        if (cm == null) return null;
        Network active = cm.getActiveNetwork();
        if (networkUsableForHttps(active)) return active;
        Network best = null;
        for (Network n : cm.getAllNetworks()) {
            if (!networkUsableForHttps(n)) continue;
            NetworkCapabilities caps = cm.getNetworkCapabilities(n);
            if (caps != null && caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) {
                return n;
            }
            if (best == null) best = n;
        }
        return best;
    }

    private boolean networkUsableForHttps(@Nullable Network n) {
        if (n == null) return false;
        ConnectivityManager cm = cm();
        if (cm == null) return false;
        NetworkCapabilities caps = cm.getNetworkCapabilities(n);
        if (caps == null) return false;
        if (!caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)) return false;
        // Prefer validated; still accept unvalidated internet (some OEMs lag VALIDATED).
        return true;
    }

    private String askOpenAi(String query, String key) throws Exception {
        URL u = new URL("https://api.openai.com/v1/chat/completions");
        HttpURLConnection c = openAiHttp(u);
        c.setConnectTimeout(12000);
        c.setReadTimeout(30000);
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Authorization", "Bearer " + key);
        c.setRequestProperty("Content-Type", "application/json");
        JSONObject req = new JSONObject();
        req.put("model", "gpt-4o-mini");
        JSONArray messages = new JSONArray();
        messages.put(new JSONObject().put("role", "system")
                .put("content", "Отвечай кратко и ясно по-русски (1–4 предложения). Опечатки и "
                        + "сокращения понимай молча. Для теорем/формул — суть без биографии. "
                        + "Арифметика — только результат. Без markdown и списков."));
        messages.put(new JSONObject().put("role", "user").put("content", query));
        req.put("messages", messages);
        byte[] payload = req.toString().getBytes(StandardCharsets.UTF_8);
        try (OutputStream os = c.getOutputStream()) {
            os.write(payload);
        }
        int code = c.getResponseCode();
        InputStream is = code >= 200 && code < 300 ? c.getInputStream() : c.getErrorStream();
        String resp = readStream(is);
        if (code < 200 || code >= 300) throw new Exception("OpenAI HTTP " + code);
        JSONObject jo = new JSONObject(resp);
        return jo.getJSONArray("choices").getJSONObject(0)
                .getJSONObject("message").getString("content").trim();
    }

    private String httpGet(String urlStr) throws Exception {
        return httpGetInternal(urlStr, true);
    }

    private String httpGetAllowEmpty(String urlStr) throws Exception {
        return httpGetInternal(urlStr, false);
    }

    private String httpGetInternal(String urlStr, boolean throwOnHttpError) throws Exception {
        URL u = new URL(urlStr);
        HttpURLConnection c = openAiHttp(u);
        c.setConnectTimeout(12000);
        c.setReadTimeout(18000);
        c.setInstanceFollowRedirects(true);
        c.setRequestProperty("User-Agent", "CgbAiBtBridge/1.6.3 (Android; BLE)");
        c.setRequestProperty("Accept", "application/json");
        c.setRequestProperty("Accept-Language", "ru,en;q=0.8");
        int code = c.getResponseCode();
        InputStream is = code >= 200 && code < 300 ? c.getInputStream() : c.getErrorStream();
        String body = readStream(is);
        if (code < 200 || code >= 300) {
            if (throwOnHttpError) throw new Exception("HTTP " + code);
            return null;
        }
        return body;
    }

    private static String readStream(InputStream is) throws Exception {
        if (is == null) return "";
        StringBuilder sb = new StringBuilder();
        try (BufferedReader br = new BufferedReader(new InputStreamReader(is, StandardCharsets.UTF_8))) {
            String line;
            while ((line = br.readLine()) != null) sb.append(line);
        }
        return sb.toString();
    }

    @SuppressLint("MissingPermission")
    private void sendAnswerChunks(String answer) throws Exception {
        byte[] utf8 = answer.getBytes(StandardCharsets.UTF_8);
        int off = 0;
        while (off < utf8.length) {
            int n = utf8SafeSlice(utf8, off, A_LINE_PAYLOAD);
            if (n <= 0) break;
            String part = new String(utf8, off, n, StandardCharsets.UTF_8);
            sendLine("A:" + part + "\n");
            off += n;
        }
    }

    /** Largest length ≤ maxLen starting at off that ends on a UTF-8 codepoint boundary. */
    private static int utf8SafeSlice(byte[] data, int off, int maxLen) {
        if (off >= data.length || maxLen <= 0) return 0;
        int limit = Math.min(maxLen, data.length - off);
        int end = off + limit;
        // Walk back while inside a continuation (10xxxxxx)
        while (end > off && (data[end - 1] & 0xC0) == 0x80) {
            end--;
        }
        if (end == off) {
            // Single incomplete lead — take full char length if possible
            int cl = utf8CharLen(data[off]);
            if (off + cl <= data.length) return cl;
            return 0;
        }
        // If we landed on a multi-byte lead that isn't fully included, back up
        int lead = end - 1;
        while (lead > off && (data[lead] & 0xC0) == 0x80) lead--;
        int cl = utf8CharLen(data[lead]);
        if (lead + cl > end) end = lead;
        return Math.max(0, end - off);
    }

    private static int utf8CharLen(byte b) {
        int v = b & 0xFF;
        if (v < 0x80) return 1;
        if ((v & 0xE0) == 0xC0) return 2;
        if ((v & 0xF0) == 0xE0) return 3;
        if ((v & 0xF8) == 0xF0) return 4;
        return 1;
    }

    @SuppressLint("MissingPermission")
    private void sendLine(String line) throws Exception {
        synchronized (writeLock) {
            if (gatt == null || rxChar == null || !connected) throw new Exception("нет BLE");
            byte[] data = line.getBytes(StandardCharsets.UTF_8);
            int off = 0;
            while (off < data.length) {
                int n = utf8SafeSlice(data, off, BLE_CHUNK_BYTES);
                if (n <= 0) throw new Exception("UTF-8 slice fail");
                byte[] slice = new byte[n];
                System.arraycopy(data, off, slice, 0, n);
                writeLatch = new CountDownLatch(1);
                lastWriteStatus.set(BluetoothGatt.GATT_FAILURE);
                rxChar.setValue(slice);
                boolean ok = gatt.writeCharacteristic(rxChar);
                if (!ok) throw new Exception("write fail");
                if (!writeLatch.await(800, TimeUnit.MILLISECONDS)) {
                    throw new Exception("write timeout");
                }
                if (lastWriteStatus.get() != BluetoothGatt.GATT_SUCCESS) {
                    throw new Exception("write status " + lastWriteStatus.get());
                }
                off += n;
                Thread.sleep(12);
            }
        }
    }

    private static String sanitizeErr(String s) {
        if (s == null) return "err";
        return s.replace('\n', ' ').replace('\r', ' ');
    }

    private static String truncate(String s, int max) {
        if (s == null) return "";
        return s.length() <= max ? s : s.substring(0, max) + "…";
    }

    @SuppressLint("MissingPermission")
    private void disconnectAll() {
        stopSoftApMode();
        disconnectBleOnly();
        setStatus("Статус: отключено");
    }

    private void setStatus(String s) {
        ui.post(() -> {
            statusText.setText(s);
            statusText.setTextColor(getResources().getColor(R.color.cgb_fg, getTheme()));
        });
    }

    private void log(String s) {
        ui.post(() -> {
            if (logBuf.length() > 8000) logBuf.delete(0, 4000);
            logBuf.append(s).append('\n');
            logText.setText(logBuf.toString());
        });
    }

    private void toast(String s) {
        ui.post(() -> Toast.makeText(this, s, Toast.LENGTH_SHORT).show());
    }

    @Override
    protected void onDestroy() {
        disconnectAll();
        ConnectivityManager cm = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
        if (cm != null && cellCb != null) {
            try { cm.unregisterNetworkCallback(cellCb); } catch (Exception ignored) {}
            cellCb = null;
        }
        net.shutdownNow();
        super.onDestroy();
    }
}
