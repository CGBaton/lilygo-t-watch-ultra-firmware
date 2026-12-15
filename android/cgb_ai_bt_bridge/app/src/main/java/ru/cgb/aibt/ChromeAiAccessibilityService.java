package ru.cgb.aibt;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.text.TextUtils;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;

import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/** Reads Chrome / Google app AI Mode (udm=50) on-screen text for BLE forward. */
public class ChromeAiAccessibilityService extends AccessibilityService {

    private static final AtomicBoolean capturing = new AtomicBoolean(false);
    private static final AtomicReference<String> pendingQuery = new AtomicReference<>("");
    private static final AtomicReference<String> lastEmitted = new AtomicReference<>("");
    private static volatile long lastChangeMs;
    private static volatile String bestCandidate = "";
    private static volatile int bestScore;

    public static void beginCapture(String query) {
        pendingQuery.set(query != null ? query.trim() : "");
        lastEmitted.set("");
        bestCandidate = "";
        bestScore = 0;
        lastChangeMs = System.currentTimeMillis();
        capturing.set(true);
    }

    public static void endCapture() {
        capturing.set(false);
        pendingQuery.set("");
    }

    public static boolean isCapturing() {
        return capturing.get();
    }

    @Override
    public void onServiceConnected() {
        AccessibilityServiceInfo info = getServiceInfo();
        if (info != null) {
            info.eventTypes = AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED
                    | AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED
                    | AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED;
            info.feedbackType = AccessibilityServiceInfo.FEEDBACK_GENERIC;
            info.notificationTimeout = 180;
            info.flags |= AccessibilityServiceInfo.FLAG_REPORT_VIEW_IDS
                    | AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS;
            setServiceInfo(info);
        }
        MainActivity.onChromeA11yState(true);
    }

    @Override
    public void onDestroy() {
        MainActivity.onChromeA11yState(false);
        super.onDestroy();
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        if (!capturing.get() || event == null) return;
        CharSequence pkgCs = event.getPackageName();
        if (pkgCs == null) return;
        String pkg = pkgCs.toString();
        if (!isGoogleUiPackage(pkg)) return;

        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) return;
        try {
            StringBuilder all = new StringBuilder();
            collectText(root, all);
            String blob = all.toString().trim();
            if (blob.length() < 40) return;

            String query = pendingQuery.get();
            String candidate = pickBestAnswer(blob, query);
            if (TextUtils.isEmpty(candidate) || candidate.length() < 40) return;

            int score = candidate.length();
            long now = System.currentTimeMillis();
            if (score >= bestScore) {
                bestScore = score;
                bestCandidate = candidate;
                lastChangeMs = now;
            }
            if (bestScore >= 80 && now - lastChangeMs >= 1600) {
                String emit = bestCandidate;
                if (!emit.equals(lastEmitted.get())) {
                    lastEmitted.set(emit);
                    capturing.set(false);
                    MainActivity.deliverChromeAiAnswer(emit, "a11y");
                }
            }
        } finally {
            root.recycle();
        }
    }

    @Override
    public void onInterrupt() {
    }

    private static boolean isGoogleUiPackage(String pkg) {
        if (pkg == null) return false;
        return pkg.equals("com.android.chrome")
                || pkg.equals("com.chrome.beta")
                || pkg.equals("com.chrome.dev")
                || pkg.equals("com.chrome.canary")
                || pkg.equals("com.google.android.apps.chrome")
                || pkg.equals("com.google.android.googlequicksearchbox")
                || pkg.contains("chrome");
    }

    private static void collectText(AccessibilityNodeInfo node, StringBuilder out) {
        if (node == null) return;
        CharSequence t = node.getText();
        if (t != null) {
            String s = t.toString().trim();
            if (!s.isEmpty()) {
                if (out.length() > 0) out.append('\n');
                out.append(s);
            }
        }
        CharSequence d = node.getContentDescription();
        if (d != null) {
            String s = d.toString().trim();
            if (!s.isEmpty() && (t == null || !s.equals(t.toString().trim()))) {
                if (out.length() > 0) out.append('\n');
                out.append(s);
            }
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                collectText(child, out);
            } finally {
                child.recycle();
            }
        }
    }

    private static String pickBestAnswer(String blob, String query) {
        String[] lines = blob.split("\\n+");
        String best = "";
        for (String line : lines) {
            String s = line.trim();
            if (s.length() < 40) continue;
            if (isUiChromeJunk(s)) continue;
            if (query != null && !query.isEmpty()) {
                String ql = query.toLowerCase(Locale.ROOT);
                String sl = s.toLowerCase(Locale.ROOT);
                if (sl.equals(ql) || (ql.length() > 12 && sl.contains(ql) && s.length() < query.length() + 30)) {
                    continue;
                }
            }
            if (s.length() > best.length()) best = s;
        }
        StringBuilder multi = new StringBuilder();
        for (String line : lines) {
            String s = line.trim();
            if (s.length() < 20 || isUiChromeJunk(s)) {
                if (multi.length() > best.length() && multi.length() >= 60) {
                    best = multi.toString().trim();
                }
                multi.setLength(0);
                continue;
            }
            if (multi.length() > 0) multi.append(' ');
            multi.append(s);
        }
        if (multi.length() > best.length() && multi.length() >= 60) {
            best = multi.toString().trim();
        }
        return best;
    }

    private static boolean isUiChromeJunk(String s) {
        String l = s.toLowerCase(Locale.ROOT);
        return l.equals("google") || l.equals("search")
                || l.contains("ai mode")
                || l.contains("sign in")
                || l.contains("tools")
                || l.contains("all results")
                || l.startsWith("http://") || l.startsWith("https://")
                || (l.length() < 50 && l.contains("cookie"));
    }
}