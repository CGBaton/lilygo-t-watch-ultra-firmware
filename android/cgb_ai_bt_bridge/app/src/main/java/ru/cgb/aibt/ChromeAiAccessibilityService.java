package ru.cgb.aibt;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.accessibilityservice.GestureDescription;
import android.graphics.Path;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityWindowInfo;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import java.util.regex.Pattern;

/**
 * Chrome Google Search → results tabs → «Режим ИИ»:
 * type the watch question into the page search field (never the omnibox),
 * submit, wait for results, tap the AI Mode chip, scrape the short top answer.
 */
public class ChromeAiAccessibilityService extends AccessibilityService {

    private static final long POLL_MS = 350;
    private static final long STABLE_MS = 2800;
    private static final long MIN_WAIT_MS = 4000;
    private static final int MIN_ANSWER_LEN = 40;
    private static final int MIN_EMIT_LEN = 45;
    /** Lead summary only — first lines of the newest AI reply (not the long bottom). */
    private static final int TOP_LINES = 5;
    private static final int TOP_MAX_CHARS = 480;

    private static final Pattern URL_RE = Pattern.compile(
            "(?i)\\b((https?://|www\\.)\\S+|\\S+\\.(com|ru|org|net|io|html)(/\\S*)?)");
    private static final Pattern CODE_RE = Pattern.compile(
            "(?i)(<script|</?div|</?span|</?html|function\\s*\\(|\\{\\s*\"|javascript:|data:text|document\\.|window\\.)");
    private static final Pattern CITE_RE = Pattern.compile(
            "\\[\\d+\\]|[\\u00B9\\u00B2\\u00B3\\u2070-\\u2079]+");

    private static final AtomicBoolean capturing = new AtomicBoolean(false);
    private static final AtomicBoolean delivered = new AtomicBoolean(false);
    private static final AtomicInteger captureGen = new AtomicInteger(0);
    private static final AtomicReference<String> pendingQuery = new AtomicReference<>("");
    private static final AtomicReference<String> lastEmitted = new AtomicReference<>("");
    private static final AtomicReference<String> baselineAnswer = new AtomicReference<>("");
    private static volatile long lastChangeMs;
    private static volatile long captureStartedMs;
    private static volatile String bestCandidate = "";
    private static volatile int bestScore;
    private static volatile boolean sawNewContent;
    private static volatile ChromeAiAccessibilityService sInstance;

    private final Handler pollHandler = new Handler(Looper.getMainLooper());
    private final Runnable pollRunnable = new Runnable() {
        @Override
        public void run() {
            if (!capturing.get() || delivered.get()) return;
            scanAllWindows();
            tryEmitIfStable();
            if (capturing.get() && !delivered.get()) {
                pollHandler.postDelayed(this, POLL_MS);
            }
        }
    };

    /**
     * Type {@code query} into the open Chrome AI Mode input and submit.
     * Returns false if no editable field / send control found.
     */
    private interface BoolWork {
        boolean run(ChromeAiAccessibilityService svc);
    }

    private static boolean runBool(BoolWork work, int timeoutSec) {
        ChromeAiAccessibilityService svc = sInstance;
        if (svc == null) return false;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        svc.pollHandler.post(() -> {
            try {
                ok.set(work.run(svc));
            } catch (Exception ignored) {
            } finally {
                done.countDown();
            }
        });
        try {
            done.await(timeoutSec, TimeUnit.SECONDS);
        } catch (InterruptedException ie) {
            Thread.currentThread().interrupt();
        }
        return ok.get();
    }

    /** True if the Google page search field (not Chrome omnibox) is visible. */
    public static boolean hasGoogleSearchField() {
        return runBool(svc -> {
            AccessibilityNodeInfo n = svc.findGoogleSearchFieldAnywhere();
            if (n == null) return false;
            n.recycle();
            return true;
        }, 3);
    }

    /** Type {@code query} into the Google search box and submit the search. */
    public static boolean typeAndSubmitGoogleSearch(String query) {
        if (TextUtils.isEmpty(query)) return false;
        return runBool(svc -> svc.typeGoogleSearch(query.trim()), 12);
    }

    /** True on Google results: «Режим ИИ» tab is visible. Homepage has no such tab. */
    public static boolean hasSearchResultsPage() {
        return runBool(ChromeAiAccessibilityService::scanHasSearchResultsPage, 3);
    }

    /** Tap «Режим ИИ» / AI Mode in the search tabs row. */
    public static boolean clickAiModeTab() {
        return runBool(ChromeAiAccessibilityService::clickAiModeTabNow, 16);
    }

    /** True if Chrome AI Mode composer (editable input) is visible. */
    public static boolean hasChatInput() {
        ChromeAiAccessibilityService svc = sInstance;
        if (svc == null) return false;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        svc.pollHandler.post(() -> {
            try {
                AccessibilityNodeInfo input = svc.findChatInputAnywhere();
                if (input != null) {
                    ok.set(true);
                    input.recycle();
                }
            } catch (Exception ignored) {
            } finally {
                done.countDown();
            }
        });
        try {
            done.await(3, TimeUnit.SECONDS);
        } catch (InterruptedException ie) {
            Thread.currentThread().interrupt();
        }
        return ok.get();
    }

    /** Click «Режим ИИ» / AI Mode / Ask controls if the composer is not ready yet. */
    public static boolean tryActivateAiModeUi() {
        ChromeAiAccessibilityService svc = sInstance;
        if (svc == null) return false;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        svc.pollHandler.post(() -> {
            try {
                ok.set(svc.clickAiModeEntryAnywhere());
            } catch (Exception ignored) {
            } finally {
                done.countDown();
            }
        });
        try {
            done.await(4, TimeUnit.SECONDS);
        } catch (InterruptedException ie) {
            Thread.currentThread().interrupt();
        }
        return ok.get();
    }

    public static boolean submitToOpenChat(String query) {
        ChromeAiAccessibilityService svc = sInstance;
        if (svc == null || TextUtils.isEmpty(query)) return false;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        svc.pollHandler.post(() -> {
            try {
                // Snapshot current screen answer before we send a new question.
                svc.scanAllWindows();
                String snap = bestCandidate;
                if (TextUtils.isEmpty(snap)) {
                    snap = lastEmitted.get();
                }
                if (!TextUtils.isEmpty(snap)) baselineAnswer.set(snap);
                ok.set(svc.typeAndSubmit(query.trim()));
            } catch (Exception e) {
                ok.set(false);
            } finally {
                done.countDown();
            }
        });
        try {
            done.await(10, TimeUnit.SECONDS);
        } catch (InterruptedException ie) {
            Thread.currentThread().interrupt();
            return false;
        }
        return ok.get();
    }

    public static void beginCapture(String query) {
        pendingQuery.set(query != null ? query.trim() : "");
        bestCandidate = "";
        bestScore = 0;
        sawNewContent = false;
        delivered.set(false);
        captureGen.incrementAndGet();
        captureStartedMs = System.currentTimeMillis();
        lastChangeMs = captureStartedMs;
        if (TextUtils.isEmpty(baselineAnswer.get()) && !TextUtils.isEmpty(lastEmitted.get())) {
            baselineAnswer.set(lastEmitted.get());
        }
        capturing.set(true);
        ChromeAiAccessibilityService svc = sInstance;
        if (svc != null) {
            svc.pollHandler.removeCallbacks(svc.pollRunnable);
            svc.pollHandler.postDelayed(svc.pollRunnable, 700);
        }
        MainActivity.onChromeCaptureProgress("жду ответ Режим ИИ");
    }

    public static void endCapture() {
        capturing.set(false);
        pendingQuery.set("");
        ChromeAiAccessibilityService svc = sInstance;
        if (svc != null) {
            svc.pollHandler.removeCallbacks(svc.pollRunnable);
        }
    }

    public static void resetForNextAsk() {
        endCapture();
        delivered.set(false);
        bestCandidate = "";
        bestScore = 0;
        sawNewContent = false;
    }

    public static boolean isCapturing() {
        return capturing.get();
    }

    public static boolean isServiceAlive() {
        return sInstance != null;
    }

    public static String getBestCandidate() {
        return bestCandidate != null ? bestCandidate : "";
    }

    @Override
    public void onServiceConnected() {
        sInstance = this;
        AccessibilityServiceInfo info = getServiceInfo();
        if (info != null) {
            info.eventTypes = AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED
                    | AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED
                    | AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED
                    | AccessibilityEvent.TYPE_VIEW_SCROLLED;
            info.feedbackType = AccessibilityServiceInfo.FEEDBACK_GENERIC;
            info.notificationTimeout = 100;
            info.packageNames = null;
            info.flags |= AccessibilityServiceInfo.FLAG_REPORT_VIEW_IDS
                    | AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS
                    | AccessibilityServiceInfo.FLAG_INCLUDE_NOT_IMPORTANT_VIEWS;
            setServiceInfo(info);
        }
        MainActivity.onChromeA11yState(true);
    }

    @Override
    public void onDestroy() {
        pollHandler.removeCallbacks(pollRunnable);
        if (sInstance == this) sInstance = null;
        MainActivity.onChromeA11yState(false);
        super.onDestroy();
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        if (!capturing.get() || delivered.get() || event == null) return;
        CharSequence pkgCs = event.getPackageName();
        if (pkgCs != null && !isGoogleUiPackage(pkgCs.toString())) return;
        scanAllWindows();
        tryEmitIfStable();
    }

    @Override
    public void onInterrupt() {
    }

    private boolean typeAndSubmit(String query) {
        AccessibilityNodeInfo input = findChatInputAnywhere();
        if (input == null) {
            MainActivity.onChromeCaptureProgress("нет поля чата ИИ");
            return false;
        }
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) root = findChromeRoot();
        try {
            input.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
            input.performAction(AccessibilityNodeInfo.ACTION_CLICK);
            try { Thread.sleep(180); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
            }
            // Re-find after focus — Chrome WebView often rebuilds the composer node.
            AccessibilityNodeInfo liveInput = findChatInputAnywhere();
            if (liveInput != null) {
                input.recycle();
                input = liveInput;
            }
            Bundle args = new Bundle();
            args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, query);
            boolean set = input.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
            if (!set) {
                input.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
                set = input.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
            }
            if (!set) {
                MainActivity.onChromeCaptureProgress("не удалось вписать вопрос");
                return false;
            }
            MainActivity.onChromeCaptureProgress("вопрос в поле чата");

            try { Thread.sleep(280); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
            }

            AccessibilityNodeInfo liveRoot = getRootInActiveWindow();
            if (liveRoot == null) liveRoot = findChromeRoot();
            boolean sent = false;
            try {
                // IME Enter often reports success without actually sending — always
                // follow with a real Send click if the query is still in the field.
                if (Build.VERSION.SDK_INT >= 30) {
                    input.performAction(
                            AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.getId());
                }
                try { Thread.sleep(180); } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                }
                sent = !composerStillHas(input, query);
                if (!sent) sent = clickSendNearComposer(input);
                if (!sent && liveRoot != null) sent = clickSendNear(liveRoot);
                if (!sent) sent = gestureTapSendNear(input, liveRoot != null ? liveRoot : root);
                try { Thread.sleep(220); } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                }
                AccessibilityNodeInfo after = findChatInputAnywhere();
                if (after != null) {
                    sent = !composerStillHas(after, query);
                    after.recycle();
                }
            } finally {
                if (liveRoot != null && liveRoot != root) liveRoot.recycle();
            }

            MainActivity.onChromeCaptureProgress(sent
                    ? "вопрос отправлен в чат"
                    : "не нажалась Отправить");
            return sent;
        } finally {
            input.recycle();
            if (root != null) root.recycle();
        }
    }

    private static boolean composerStillHas(AccessibilityNodeInfo input, String query) {
        if (input == null || TextUtils.isEmpty(query)) return false;
        try {
            input.refresh();
        } catch (Exception ignored) {
        }
        CharSequence t = input.getText();
        if (t == null) return false;
        String s = t.toString().trim();
        return s.equals(query) || s.contains(query);
    }

    private AccessibilityNodeInfo findChromeRoot() {
        if (Build.VERSION.SDK_INT < 21) return null;
        List<AccessibilityWindowInfo> windows = getWindows();
        if (windows == null) return null;
        for (AccessibilityWindowInfo w : windows) {
            if (w == null) continue;
            AccessibilityNodeInfo r = w.getRoot();
            if (r == null) continue;
            CharSequence pkg = r.getPackageName();
            if (pkg != null && isGoogleUiPackage(pkg.toString())) return r;
            r.recycle();
        }
        return null;
    }

    /** Chrome AI Mode uses several windows; composer is often not in the active root. */
    private AccessibilityNodeInfo findChatInputAnywhere() {
        List<AccessibilityNodeInfo> roots = new ArrayList<>();
        boolean scannedWindows = false;
        if (Build.VERSION.SDK_INT >= 21) {
            List<AccessibilityWindowInfo> windows = getWindows();
            if (windows != null) {
                scannedWindows = true;
                for (AccessibilityWindowInfo w : windows) {
                    if (w == null) continue;
                    AccessibilityNodeInfo r = w.getRoot();
                    if (r == null) continue;
                    CharSequence pkg = r.getPackageName();
                    if (pkg != null && isGoogleUiPackage(pkg.toString())) {
                        roots.add(r);
                    } else {
                        r.recycle();
                    }
                }
            }
        }
        if (!scannedWindows || roots.isEmpty()) {
            AccessibilityNodeInfo active = getRootInActiveWindow();
            if (active != null) roots.add(active);
        }
        AccessibilityNodeInfo best = null;
        int bestScore = Integer.MIN_VALUE;
        try {
            for (AccessibilityNodeInfo root : roots) {
                AccessibilityNodeInfo cand = findChatInput(root);
                if (cand == null) continue;
                int sc = scoreAiComposer(cand);
                if (sc > bestScore) {
                    if (best != null) best.recycle();
                    best = cand;
                    bestScore = sc;
                } else {
                    cand.recycle();
                }
            }
        } finally {
            for (AccessibilityNodeInfo root : roots) {
                try { root.recycle(); } catch (Exception ignored) {}
            }
        }
        return best;
    }

    private boolean clickAiModeEntryAnywhere() {
        AccessibilityNodeInfo active = getRootInActiveWindow();
        if (active != null) {
            try {
                if (clickAiModeEntry(active)) return true;
            } finally {
                active.recycle();
            }
        }
        if (Build.VERSION.SDK_INT < 21) return false;
        List<AccessibilityWindowInfo> windows = getWindows();
        if (windows == null) return false;
        for (AccessibilityWindowInfo w : windows) {
            if (w == null) continue;
            AccessibilityNodeInfo r = w.getRoot();
            if (r == null) continue;
            try {
                CharSequence pkg = r.getPackageName();
                if (pkg != null && isGoogleUiPackage(pkg.toString()) && clickAiModeEntry(r)) {
                    return true;
                }
            } finally {
                r.recycle();
            }
        }
        return false;
    }

    private boolean clickAiModeEntry(AccessibilityNodeInfo node) {
        if (node == null) return false;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String label = ((t != null ? t : "") + " " + (d != null ? d : ""))
                .toLowerCase(Locale.ROOT).trim();
        boolean match = label.contains("режим ии") || label.contains("ai mode")
                || label.equals("ии") || label.equals("ai")
                || label.contains("ask ai") || label.contains("try ai")
                || label.contains("спросить ии") || label.contains("агент");
        if (match && (node.isClickable() || node.isFocusable())) {
            AccessibilityNodeInfo clickable = node;
            AccessibilityNodeInfo toRecycle = null;
            while (clickable != null && !clickable.isClickable()) {
                AccessibilityNodeInfo p = clickable.getParent();
                if (toRecycle != null) toRecycle.recycle();
                toRecycle = p;
                clickable = p;
            }
            boolean ok = false;
            if (clickable != null && clickable.isClickable()) {
                ok = clickable.performAction(AccessibilityNodeInfo.ACTION_CLICK);
            }
            if (toRecycle != null && toRecycle != node) toRecycle.recycle();
            if (ok) return true;
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                if (clickAiModeEntry(c)) return true;
            } finally {
                c.recycle();
            }
        }
        return false;
    }

    private List<AccessibilityNodeInfo> googleUiRoots() {
        List<AccessibilityNodeInfo> roots = new ArrayList<>();
        boolean scannedWindows = false;
        if (Build.VERSION.SDK_INT >= 21) {
            List<AccessibilityWindowInfo> windows = getWindows();
            if (windows != null) {
                scannedWindows = true;
                for (AccessibilityWindowInfo w : windows) {
                    if (w == null) continue;
                    AccessibilityNodeInfo r = w.getRoot();
                    if (r == null) continue;
                    CharSequence pkg = r.getPackageName();
                    if (pkg != null && isGoogleUiPackage(pkg.toString())) {
                        roots.add(r);
                    } else {
                        r.recycle();
                    }
                }
            }
        }
        if (!scannedWindows || roots.isEmpty()) {
            AccessibilityNodeInfo active = getRootInActiveWindow();
            if (active != null) roots.add(active);
        }
        return roots;
    }

    private static void recycleAll(List<AccessibilityNodeInfo> nodes) {
        if (nodes == null) return;
        for (AccessibilityNodeInfo n : nodes) {
            try { n.recycle(); } catch (Exception ignored) {}
        }
    }

    private AccessibilityNodeInfo findGoogleSearchFieldAnywhere() {
        List<AccessibilityNodeInfo> roots = googleUiRoots();
        AccessibilityNodeInfo best = null;
        int bestScore = Integer.MIN_VALUE;
        try {
            for (AccessibilityNodeInfo root : roots) {
                List<AccessibilityNodeInfo> edits = new ArrayList<>();
                collectEditables(root, edits);
                for (AccessibilityNodeInfo n : edits) {
                    int sc = scoreGoogleSearchBox(n);
                    if (sc > bestScore) {
                        if (best != null) best.recycle();
                        best = AccessibilityNodeInfo.obtain(n);
                        bestScore = sc;
                    }
                }
                recycleAll(edits);
            }
        } finally {
            recycleAll(roots);
        }
        if (bestScore < 25) {
            if (best != null) best.recycle();
            return null;
        }
        return best;
    }

    private static String nodeBlob(AccessibilityNodeInfo n) {
        CharSequence h = null;
        if (Build.VERSION.SDK_INT >= 26) h = n.getHintText();
        CharSequence t = n.getText();
        CharSequence d = n.getContentDescription();
        String viewId = n.getViewIdResourceName() != null ? n.getViewIdResourceName() : "";
        return ((h != null ? h : "") + " " + (t != null ? t : "") + " "
                + (d != null ? d : "") + " " + viewId).toLowerCase(Locale.ROOT);
    }

    /** Chrome address / omnibox — never type the watch question here. */
    private static boolean isChromeOmnibox(AccessibilityNodeInfo n) {
        if (n == null) return true;
        String viewId = n.getViewIdResourceName() != null
                ? n.getViewIdResourceName().toLowerCase(Locale.ROOT) : "";
        if (viewId.contains("url_bar") || viewId.contains("location_bar")
                || viewId.contains("omnibox") || viewId.contains("search_box_text")
                || viewId.contains("url_bar_container")) {
            return true;
        }
        CharSequence cls = n.getClassName();
        String c = cls != null ? cls.toString().toLowerCase(Locale.ROOT) : "";
        if (c.contains("urlbar") || c.contains("omnibox")) return true;
        String blob = nodeBlob(n);
        return blobContainsAny(blob,
                "search or type", "type web address", "type a url",
                "поиск или введите", "введите запрос или url",
                "найдите в google или", "search or type url",
                "address bar", "адресная строка", "omnibox");
    }

    private static boolean inWebView(AccessibilityNodeInfo n) {
        AccessibilityNodeInfo p = n.getParent();
        int guard = 0;
        while (p != null && guard++ < 14) {
            CharSequence cls = p.getClassName();
            if (cls != null && cls.toString().toLowerCase(Locale.ROOT).contains("webview")) {
                p.recycle();
                return true;
            }
            AccessibilityNodeInfo next = p.getParent();
            p.recycle();
            p = next;
        }
        if (p != null) p.recycle();
        return false;
    }

    private static int scoreGoogleSearchBox(AccessibilityNodeInfo n) {
        if (n == null || !isTextInput(n)) return -1000;
        if (isChromeOmnibox(n)) return -1000;
        String blob = nodeBlob(n);
        if (blobContainsAny(blob,
                "review", "feedback", "отзыв", "password", "location",
                "ask anything", "спросите что угодно", "enter a prompt")) {
            return -1000;
        }
        Rect r = new Rect();
        n.getBoundsInScreen(r);
        int wPx = Math.max(1, r.width());
        int hPx = Math.max(1, r.height());
        if (wPx < 140 || hPx < 32) return -1000;
        // Native Chrome toolbar fields sit at the very top — skip them.
        String viewId = n.getViewIdResourceName() != null
                ? n.getViewIdResourceName().toLowerCase(Locale.ROOT) : "";
        if (viewId.startsWith("com.android.chrome:id/") && r.top < 280) return -1000;

        int sc = 10;
        if (inWebView(n)) sc += 40;
        if (blobContainsAny(blob,
                "поиск в google", "search google", "google search",
                "найти в google", "поиск google", "search with google")) {
            sc += 50;
        }
        CharSequence pkg = n.getPackageName();
        if (pkg != null && pkg.toString().contains("googlequicksearchbox")) sc += 25;
        if (wPx > 300) sc += 15;
        if (r.top > 160) sc += 10;
        if (n.isFocused()) sc += 5;
        return sc;
    }

    private boolean typeGoogleSearch(String query) {
        AccessibilityNodeInfo input = findGoogleSearchFieldAnywhere();
        if (input == null) {
            MainActivity.onChromeCaptureProgress("нет поля поиска Google");
            return false;
        }
        try {
            input.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
            input.performAction(AccessibilityNodeInfo.ACTION_CLICK);
            try { Thread.sleep(220); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
            }
            AccessibilityNodeInfo live = findGoogleSearchFieldAnywhere();
            if (live != null) {
                input.recycle();
                input = live;
            }
            if (isChromeOmnibox(input)) {
                MainActivity.onChromeCaptureProgress("отказ: это адресная строка");
                return false;
            }
            Bundle args = new Bundle();
            args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, query);
            boolean set = input.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
            if (!set) {
                input.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
                set = input.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
            }
            if (!set) {
                MainActivity.onChromeCaptureProgress("не удалось вписать вопрос в поиск");
                return false;
            }
            MainActivity.onChromeCaptureProgress("вопрос в поле поиска Google");
            try { Thread.sleep(280); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
            }
            if (Build.VERSION.SDK_INT >= 30) {
                input.performAction(
                        AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.getId());
            }
            try { Thread.sleep(450); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
            }
            if (!scanHasSearchResultsPage()) {
                clickGoogleSearchSubmit(input);
                try { Thread.sleep(400); } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                }
            }
            MainActivity.onChromeCaptureProgress("поиск отправлен");
            return true;
        } finally {
            input.recycle();
        }
    }

    private boolean clickGoogleSearchSubmit(AccessibilityNodeInfo input) {
        List<AccessibilityNodeInfo> roots = googleUiRoots();
        try {
            Rect in = new Rect();
            if (input != null) input.getBoundsInScreen(in);
            for (AccessibilityNodeInfo root : roots) {
                List<AccessibilityNodeInfo> clicks = new ArrayList<>();
                collectClickables(root, clicks);
                AccessibilityNodeInfo best = null;
                int bestDist = Integer.MAX_VALUE;
                for (AccessibilityNodeInfo c : clicks) {
                    String label = nodeBlob(c);
                    boolean searchBtn = blobContainsAny(label,
                            "поиск в google", "google search", "submit");
                    if (!searchBtn) continue;
                    if (blobContainsAny(label, "картинк", "images", "голос", "voice", "mic",
                            "искусственн", "камер", "фото", "ai mode", "режим ии")) {
                        continue;
                    }
                    Rect r = new Rect();
                    c.getBoundsInScreen(r);
                    int dist = Math.abs(r.centerY() - in.centerY())
                            + Math.abs(r.centerX() - in.right);
                    if (dist < bestDist) {
                        if (best != null) best.recycle();
                        best = AccessibilityNodeInfo.obtain(c);
                        bestDist = dist;
                    }
                }
                recycleAll(clicks);
                if (best != null) {
                    try {
                        if (performClick(best) || gestureTapNode(best)) return true;
                    } finally {
                        best.recycle();
                    }
                }
            }
        } finally {
            recycleAll(roots);
        }
        return false;
    }

    private boolean scanHasSearchResultsPage() {
        AccessibilityNodeInfo chip = findAiModeChipAnywhere();
        if (chip != null) {
            chip.recycle();
            return true;
        }
        List<AccessibilityNodeInfo> roots = googleUiRoots();
        try {
            for (AccessibilityNodeInfo root : roots) {
                if (nodeTreeHasSearchUrl(root)) return true;
            }
            return false;
        } finally {
            recycleAll(roots);
        }
    }

    private static boolean nodeTreeHasSearchUrl(AccessibilityNodeInfo node) {
        if (node == null) return false;
        String viewId = node.getViewIdResourceName() != null
                ? node.getViewIdResourceName() : "";
        if (viewId.contains("url_bar")) {
            CharSequence t = node.getText();
            String u = t != null ? t.toString().toLowerCase(Locale.ROOT) : "";
            if (u.contains("/search") || u.contains("q=")) return true;
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                if (nodeTreeHasSearchUrl(c)) return true;
            } finally {
                c.recycle();
            }
        }
        return false;
    }

    private boolean clickAiModeTabNow() {
        for (int attempt = 0; attempt < 5; attempt++) {
            AccessibilityNodeInfo chip = findAiModeChipAnywhere();
            if (chip != null) {
                try {
                    boolean ok = performClick(chip) || gestureTapNode(chip);
                    if (ok) {
                        MainActivity.onChromeCaptureProgress("нажат Режим ИИ");
                        return true;
                    }
                } finally {
                    chip.recycle();
                }
            }
            scrollSearchTabsForward();
            try { Thread.sleep(350); } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
                break;
            }
        }
        MainActivity.onChromeCaptureProgress("нет вкладки Режим ИИ");
        return false;
    }

    private AccessibilityNodeInfo findAiModeChipAnywhere() {
        List<AccessibilityNodeInfo> roots = googleUiRoots();
        AccessibilityNodeInfo best = null;
        int bestScore = Integer.MIN_VALUE;
        int tabY = findSearchTabRowY(roots);
        try {
            for (AccessibilityNodeInfo root : roots) {
                AccessibilityNodeInfo cand = findAiModeChip(root, tabY);
                if (cand == null) continue;
                int sc = 10;
                Rect r = new Rect();
                cand.getBoundsInScreen(r);
                if (tabY > 0 && Math.abs(r.centerY() - tabY) < 80) sc += 40;
                if (cand.isClickable()) sc += 10;
                if (sc > bestScore) {
                    if (best != null) best.recycle();
                    best = cand;
                    bestScore = sc;
                } else {
                    cand.recycle();
                }
            }
        } finally {
            recycleAll(roots);
        }
        return best;
    }

    private static int findSearchTabRowY(List<AccessibilityNodeInfo> roots) {
        for (AccessibilityNodeInfo root : roots) {
            int y = findLabelCenterY(root, "картинки", "images", "видео", "videos");
            if (y > 0) return y;
        }
        return -1;
    }

    private static int findLabelCenterY(AccessibilityNodeInfo node, String... labels) {
        if (node == null) return -1;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String blob = ((t != null ? t : "") + " " + (d != null ? d : ""))
                .toLowerCase(Locale.ROOT).trim();
        for (String lab : labels) {
            if (blob.equals(lab) || blob.contains(lab)) {
                Rect r = new Rect();
                node.getBoundsInScreen(r);
                if (r.height() > 0) return r.centerY();
            }
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                int y = findLabelCenterY(c, labels);
                if (y > 0) return y;
            } finally {
                c.recycle();
            }
        }
        return -1;
    }

    private AccessibilityNodeInfo findAiModeChip(AccessibilityNodeInfo node, int tabY) {
        if (node == null) return null;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String label = ((t != null ? t : "") + " " + (d != null ? d : ""))
                .toLowerCase(Locale.ROOT).trim();
        boolean match = (label.equals("режим ии") || label.equals("ai mode")
                || label.equals("режим ai") || label.startsWith("режим ии ")
                || label.startsWith("ai mode"))
                && !label.contains("истори");
        if (match) {
            Rect r = new Rect();
            node.getBoundsInScreen(r);
            boolean nearTabs = tabY <= 0 || Math.abs(r.centerY() - tabY) < 120;
            if (nearTabs && r.width() > 20 && r.height() > 16) {
                AccessibilityNodeInfo clickable = AccessibilityNodeInfo.obtain(node);
                AccessibilityNodeInfo walk = node.getParent();
                int guard = 0;
                while (walk != null && !clickable.isClickable() && guard++ < 4) {
                    if (walk.isClickable()) {
                        clickable.recycle();
                        clickable = walk;
                        walk = null;
                        break;
                    }
                    AccessibilityNodeInfo next = walk.getParent();
                    walk.recycle();
                    walk = next;
                }
                if (walk != null) walk.recycle();
                return clickable;
            }
        }
        AccessibilityNodeInfo best = null;
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                AccessibilityNodeInfo found = findAiModeChip(c, tabY);
                if (found != null) {
                    if (best != null) best.recycle();
                    best = found;
                }
            } finally {
                c.recycle();
            }
        }
        return best;
    }

    private void scrollSearchTabsForward() {
        List<AccessibilityNodeInfo> roots = googleUiRoots();
        try {
            for (AccessibilityNodeInfo root : roots) {
                AccessibilityNodeInfo tab = findNodeByExactish(root, "картинки", "images", "видео");
                if (tab == null) continue;
                try {
                    AccessibilityNodeInfo walk = tab.getParent();
                    int guard = 0;
                    while (walk != null && guard++ < 6) {
                        if (walk.isScrollable()) {
                            walk.performAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD);
                            walk.recycle();
                            return;
                        }
                        AccessibilityNodeInfo next = walk.getParent();
                        walk.recycle();
                        walk = next;
                    }
                    if (walk != null) walk.recycle();
                } finally {
                    tab.recycle();
                }
            }
        } finally {
            recycleAll(roots);
        }
    }

    private static AccessibilityNodeInfo findNodeByExactish(AccessibilityNodeInfo node, String... labels) {
        if (node == null) return null;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String blob = ((t != null ? t : "") + " " + (d != null ? d : ""))
                .toLowerCase(Locale.ROOT).trim();
        for (String lab : labels) {
            if (blob.equals(lab) || blob.contains(lab)) {
                return AccessibilityNodeInfo.obtain(node);
            }
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                AccessibilityNodeInfo found = findNodeByExactish(c, labels);
                if (found != null) return found;
            } finally {
                c.recycle();
            }
        }
        return null;
    }

    /**
     * AI Mode chat composer only. Rejects omnibox, review/feedback, rating, search.
     * Returns null if no confident match (do not fall back to random EditText).
     */
    private AccessibilityNodeInfo findChatInput(AccessibilityNodeInfo root) {
        List<AccessibilityNodeInfo> edits = new ArrayList<>();
        collectEditables(root, edits);
        if (edits.isEmpty()) return null;

        AccessibilityNodeInfo best = null;
        int bestScore = Integer.MIN_VALUE;
        for (AccessibilityNodeInfo n : edits) {
            int sc = scoreAiComposer(n);
            if (sc > bestScore) {
                if (best != null) best.recycle();
                best = AccessibilityNodeInfo.obtain(n);
                bestScore = sc;
            }
        }
        for (AccessibilityNodeInfo n : edits) n.recycle();
        // Reject only hard-junk / tiny crumbs. Wide bottom Chrome fields must match
        // even when the hint is empty (WebView often hides "Спросите…").
        if (bestScore < 20) {
            if (best != null) best.recycle();
            return null;
        }
        return best;
    }

    private static boolean isTextInput(AccessibilityNodeInfo n) {
        if (n == null) return false;
        if (n.isEditable()) return true;
        CharSequence cls = n.getClassName();
        if (cls != null && cls.toString().toLowerCase(Locale.ROOT).contains("edittext")) {
            return true;
        }
        if (Build.VERSION.SDK_INT >= 21) {
            List<AccessibilityNodeInfo.AccessibilityAction> actions = n.getActionList();
            if (actions != null) {
                for (AccessibilityNodeInfo.AccessibilityAction a : actions) {
                    if (a != null && a.getId() == AccessibilityNodeInfo.ACTION_SET_TEXT) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    private static int scoreAiComposer(AccessibilityNodeInfo n) {
        if (n == null || !isTextInput(n)) return -1000;
        CharSequence h = null;
        if (Build.VERSION.SDK_INT >= 26) h = n.getHintText();
        CharSequence t = n.getText();
        CharSequence d = n.getContentDescription();
        String viewId = n.getViewIdResourceName() != null ? n.getViewIdResourceName() : "";
        String blob = ((h != null ? h : "") + " " + (t != null ? t : "") + " "
                + (d != null ? d : "") + " " + viewId).toLowerCase(Locale.ROOT);

        // Hard reject: reviews / feedback / rating / search / omnibox.
        if (blobContainsAny(blob,
                "review", "feedback", "отзыв", "оценк", "rating", "rate this",
                "комментар", "comment", "report a", "жалоб", "survey", "опрос",
                "omnibox", "address", "url bar", "поиск google", "search google",
                "search or type", "введите запрос", "location", "password")) {
            return -1000;
        }

        int sc = 20;
        if (n.isFocused()) sc += 10;
        if (n.isMultiLine()) sc += 25;

        // Positive AI composer hints.
        if (blobContainsAny(blob,
                "ask anything", "ask ai", "спросите", "спросить", "что угодно",
                "message", "сообщен", "prompt", "enter a prompt",
                "напишите", "режим ии", "ai mode", "chat")) {
            sc += 50;
        }
        if (blobContainsAny(blob, "ии", "ai")) sc += 10;

        Rect r = new Rect();
        n.getBoundsInScreen(r);
        int hPx = Math.max(1, r.height());
        int wPx = Math.max(1, r.width());
        // Composer is usually wide and near the bottom.
        if (wPx > 350) sc += 20;
        if (hPx >= 48 && hPx <= 280) sc += 15;
        if (r.bottom > 1200) sc += 25;
        else if (r.bottom > 800) sc += 10;
        // Tiny fields are often stars/search crumbs.
        if (wPx < 120 || hPx < 36) sc -= 40;

        // Prefer fields that have a send-like sibling nearby.
        if (hasNearbySendCue(n)) sc += 35;

        return sc;
    }

    private static boolean blobContainsAny(String blob, String... keys) {
        if (blob == null) return false;
        for (String k : keys) {
            if (blob.contains(k)) return true;
        }
        return false;
    }

    private static boolean hasNearbySendCue(AccessibilityNodeInfo n) {
        AccessibilityNodeInfo p = n.getParent();
        if (p == null) return false;
        try {
            AccessibilityNodeInfo s = findSendButton(p);
            if (s != null) {
                s.recycle();
                return true;
            }
            AccessibilityNodeInfo c = findClickableSendIn(p);
            if (c != null) {
                c.recycle();
                return true;
            }
            return false;
        } finally {
            p.recycle();
        }
    }

    private static void collectEditables(AccessibilityNodeInfo node, List<AccessibilityNodeInfo> out) {
        if (node == null) return;
        if (isTextInput(node)) {
            out.add(AccessibilityNodeInfo.obtain(node));
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                collectEditables(c, out);
            } finally {
                c.recycle();
            }
        }
    }

    /** Click Send in the same toolbar/row as the composer. */
    private boolean clickSendNearComposer(AccessibilityNodeInfo input) {
        if (input == null) return false;
        AccessibilityNodeInfo walk = AccessibilityNodeInfo.obtain(input);
        for (int depth = 0; depth < 5 && walk != null; depth++) {
            AccessibilityNodeInfo send = findSendButton(walk);
            if (send == null) send = findClickableSendIn(walk);
            if (send != null) {
                try {
                    boolean ok = performClick(send);
                    if (ok) return true;
                    ok = gestureTapNode(send);
                    if (ok) return true;
                } finally {
                    send.recycle();
                }
            }
            AccessibilityNodeInfo parent = walk.getParent();
            walk.recycle();
            walk = parent;
        }
        if (walk != null) walk.recycle();
        return false;
    }

    private boolean clickSendNear(AccessibilityNodeInfo root) {
        if (root == null) return false;
        AccessibilityNodeInfo send = findSendButton(root);
        if (send == null) send = findClickableSendIn(root);
        if (send == null) return false;
        try {
            return performClick(send) || gestureTapNode(send);
        } finally {
            send.recycle();
        }
    }

    private static boolean performClick(AccessibilityNodeInfo node) {
        if (node == null) return false;
        if (node.isClickable()) {
            return node.performAction(AccessibilityNodeInfo.ACTION_CLICK);
        }
        AccessibilityNodeInfo p = node.getParent();
        int guard = 0;
        while (p != null && guard++ < 4) {
            if (p.isClickable()) {
                boolean ok = p.performAction(AccessibilityNodeInfo.ACTION_CLICK);
                p.recycle();
                return ok;
            }
            AccessibilityNodeInfo next = p.getParent();
            p.recycle();
            p = next;
        }
        if (p != null) p.recycle();
        return node.performAction(AccessibilityNodeInfo.ACTION_CLICK);
    }

    private boolean gestureTapSendNear(AccessibilityNodeInfo input, AccessibilityNodeInfo root) {
        if (input == null || root == null) return false;
        Rect in = new Rect();
        input.getBoundsInScreen(in);
        AccessibilityNodeInfo best = null;
        int bestDist = Integer.MAX_VALUE;
        List<AccessibilityNodeInfo> cands = new ArrayList<>();
        collectClickables(root, cands);
        for (AccessibilityNodeInfo c : cands) {
            Rect r = new Rect();
            c.getBoundsInScreen(r);
            // Same vertical band, to the right of composer.
            if (Math.abs(r.centerY() - in.centerY()) > 120) continue;
            if (r.centerX() < in.centerX()) continue;
            if (!looksLikeSendControl(c) && r.width() > 120) continue;
            int dist = Math.abs(r.centerX() - in.right) + Math.abs(r.centerY() - in.centerY());
            if (dist < bestDist) {
                if (best != null) best.recycle();
                best = AccessibilityNodeInfo.obtain(c);
                bestDist = dist;
            }
        }
        for (AccessibilityNodeInfo c : cands) c.recycle();
        if (best == null) return false;
        try {
            return performClick(best) || gestureTapNode(best);
        } finally {
            best.recycle();
        }
    }

    private boolean gestureTapNode(AccessibilityNodeInfo node) {
        if (node == null || Build.VERSION.SDK_INT < 24) return false;
        Rect r = new Rect();
        node.getBoundsInScreen(r);
        if (r.width() <= 0 || r.height() <= 0) return false;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        Path path = new Path();
        path.moveTo(r.exactCenterX(), r.exactCenterY());
        GestureDescription.StrokeDescription stroke =
                new GestureDescription.StrokeDescription(path, 0, 60);
        GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
        boolean started = dispatchGesture(gesture, new GestureResultCallback() {
            @Override
            public void onCompleted(GestureDescription gestureDescription) {
                ok.set(true);
                done.countDown();
            }

            @Override
            public void onCancelled(GestureDescription gestureDescription) {
                done.countDown();
            }
        }, null);
        if (!started) return false;
        try {
            done.await(2, TimeUnit.SECONDS);
        } catch (InterruptedException ie) {
            Thread.currentThread().interrupt();
        }
        return ok.get();
    }

    private static void collectClickables(AccessibilityNodeInfo node, List<AccessibilityNodeInfo> out) {
        if (node == null) return;
        if (node.isClickable()) out.add(AccessibilityNodeInfo.obtain(node));
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                collectClickables(c, out);
            } finally {
                c.recycle();
            }
        }
    }

    private static boolean looksLikeSendControl(AccessibilityNodeInfo node) {
        if (node == null) return false;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String id = node.getViewIdResourceName() != null ? node.getViewIdResourceName() : "";
        String label = ((t != null ? t : "") + " " + (d != null ? d : "") + " " + id)
                .toLowerCase(Locale.ROOT).trim();
        if (label.contains("feedback") || label.contains("отзыв") || label.contains("review")
                || label.contains("thumb") || label.contains("like") || label.contains("share")
                || label.contains("поделиться") || label.contains("mic") || label.contains("микроф")) {
            return false;
        }
        if (label.equals("send") || label.equals("отправить") || label.equals("submit")
                || label.contains("send message") || label.contains("отправить сообщ")
                || label.contains("arrow_upward") || label.contains("arrow upward")
                || label.contains("send_button") || label.contains("ic_send")
                || label.equals("arrow forward") || label.contains("отправ")) {
            return true;
        }
        Rect r = new Rect();
        node.getBoundsInScreen(r);
        // Small square icon next to composer often is send with empty label.
        return node.isClickable() && r.width() > 24 && r.width() < 140
                && r.height() > 24 && r.height() < 140;
    }

    private static AccessibilityNodeInfo findSendButton(AccessibilityNodeInfo node) {
        if (node == null) return null;
        if (looksLikeSendControl(node)) {
            CharSequence t = node.getText();
            CharSequence d = node.getContentDescription();
            String id = node.getViewIdResourceName() != null ? node.getViewIdResourceName() : "";
            String label = ((t != null ? t : "") + " " + (d != null ? d : "") + " " + id)
                    .toLowerCase(Locale.ROOT);
            // Prefer explicitly labeled send over generic small icons at this stage.
            if (label.contains("send") || label.contains("отправ") || label.contains("arrow")
                    || label.contains("submit")) {
                return AccessibilityNodeInfo.obtain(node);
            }
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo c = node.getChild(i);
            if (c == null) continue;
            try {
                AccessibilityNodeInfo found = findSendButton(c);
                if (found != null) return found;
            } finally {
                c.recycle();
            }
        }
        return null;
    }

    private static AccessibilityNodeInfo findClickableSendIn(AccessibilityNodeInfo node) {
        if (node == null) return null;
        List<AccessibilityNodeInfo> all = new ArrayList<>();
        collectClickables(node, all);
        AccessibilityNodeInfo best = null;
        for (AccessibilityNodeInfo c : all) {
            if (!looksLikeSendControl(c)) continue;
            CharSequence t = c.getText();
            CharSequence d = c.getContentDescription();
            String id = c.getViewIdResourceName() != null ? c.getViewIdResourceName() : "";
            String label = ((t != null ? t : "") + " " + (d != null ? d : "") + " " + id)
                    .toLowerCase(Locale.ROOT);
            boolean labeled = label.contains("send") || label.contains("отправ")
                    || label.contains("arrow") || label.contains("submit");
            if (labeled) {
                if (best != null) best.recycle();
                best = AccessibilityNodeInfo.obtain(c);
                break;
            }
            if (best == null) best = AccessibilityNodeInfo.obtain(c);
        }
        for (AccessibilityNodeInfo c : all) c.recycle();
        return best;
    }

    private void scanAllWindows() {
        List<UiFrag> frags = new ArrayList<>();

        AccessibilityNodeInfo active = getRootInActiveWindow();
        if (active != null) {
            try {
                collectFrags(active, frags);
            } finally {
                active.recycle();
            }
        }

        if (Build.VERSION.SDK_INT >= 21) {
            List<AccessibilityWindowInfo> windows = getWindows();
            if (windows != null) {
                for (AccessibilityWindowInfo w : windows) {
                    if (w == null) continue;
                    AccessibilityNodeInfo root = w.getRoot();
                    if (root == null) continue;
                    try {
                        CharSequence pkg = root.getPackageName();
                        if (pkg != null && !isGoogleUiPackage(pkg.toString())) continue;
                        collectFrags(root, frags);
                    } finally {
                        root.recycle();
                    }
                }
            }
        }

        List<String> lines = mergeFragsToLines(frags);
        if (lines.isEmpty()) return;
        String query = pendingQuery.get();
        String candidate = extractAnswer(lines, query);
        candidate = finalizeAnswer(candidate, query);
        if (TextUtils.isEmpty(candidate) || candidate.length() < MIN_ANSWER_LEN) return;
        if (isStaleOrBaseline(candidate)) return;

        int score = scoreCandidate(candidate, query);
        if (score < 40) return;

        long now = System.currentTimeMillis();
        if (!acceptLeadCandidate(candidate)) return;
        bestScore = Math.max(bestScore, score);
        bestCandidate = candidate;
        lastChangeMs = now;
        sawNewContent = true;
        MainActivity.onChromeCaptureProgress("краткий ответ · " + candidate.length() + " симв.");
    }

    /**
     * Keep the candidate that starts at THIS answer's lead.
     * Never replace a true lead with a later / mid-answer block.
     */
    private static boolean acceptLeadCandidate(String candidate) {
        if (TextUtils.isEmpty(candidate)) return false;
        if (TextUtils.isEmpty(bestCandidate)) return true;
        String best = bestCandidate.trim();
        String next = candidate.trim();
        int nBest = Math.min(28, best.length());
        int nNext = Math.min(28, next.length());
        if (nBest < 12 || nNext < 12) {
            return next.length() >= best.length();
        }
        String bestHead = best.substring(0, nBest);
        String nextHead = next.substring(0, nNext);
        // Same lead, still streaming: keep the longer prefix of the same start.
        if (next.startsWith(bestHead) || best.startsWith(nextHead)) {
            return next.length() >= best.length() || next.startsWith(bestHead);
        }
        // New text starts earlier and still contains the old lead → old was mid-answer.
        if (next.contains(bestHead) && !best.contains(nextHead)) {
            return true;
        }
        // Different start that does not contain the current lead: later block, ignore.
        return false;
    }

    private static boolean isStaleOrBaseline(String candidate) {
        String prev = lastEmitted.get();
        String base = baselineAnswer.get();
        if (!TextUtils.isEmpty(prev) && similarText(candidate, prev)) return true;
        if (!TextUtils.isEmpty(base) && similarText(candidate, base)) return true;
        return false;
    }

    private static boolean similarText(String a, String b) {
        if (a == null || b == null) return false;
        String x = a.trim();
        String y = b.trim();
        if (x.equals(y)) return true;
        int n = Math.min(80, Math.min(x.length(), y.length()));
        if (n >= 40 && x.regionMatches(true, 0, y, 0, n)) return true;
        if (x.length() > 60 && y.length() > 60) {
            if (x.contains(y.substring(0, Math.min(50, y.length())))
                    || y.contains(x.substring(0, Math.min(50, x.length())))) {
                return true;
            }
        }
        return false;
    }

    private void tryEmitIfStable() {
        if (delivered.get() || !capturing.get()) return;
        if (!sawNewContent) return;
        String emit = bestCandidate;
        if (TextUtils.isEmpty(emit) || emit.length() < MIN_EMIT_LEN) return;
        if (isStaleOrBaseline(emit)) return;
        long now = System.currentTimeMillis();
        if (now - captureStartedMs < MIN_WAIT_MS) return;
        if (now - lastChangeMs < STABLE_MS) return;
        emitOnce(emit);
    }

    private void emitOnce(String text) {
        String clean = finalizeAnswer(text, pendingQuery.get());
        if (TextUtils.isEmpty(clean) || clean.length() < MIN_EMIT_LEN) return;
        if (isStaleOrBaseline(clean)) return;
        if (!delivered.compareAndSet(false, true)) return;
        capturing.set(false);
        lastEmitted.set(clean);
        pollHandler.removeCallbacks(pollRunnable);
        MainActivity.onChromeCaptureProgress("ответ пойман · отправка");
        MainActivity.deliverChromeAiAnswer(clean, "a11y");
    }

    private static boolean isGoogleUiPackage(String pkg) {
        if (pkg == null) return false;
        String p = pkg.toLowerCase(Locale.ROOT);
        return p.equals("com.android.chrome")
                || p.equals("com.chrome.beta")
                || p.equals("com.chrome.dev")
                || p.equals("com.chrome.canary")
                || p.equals("com.google.android.apps.chrome")
                || p.equals("com.google.android.googlequicksearchbox")
                || p.contains("chrome")
                || p.contains("googlequicksearchbox");
    }

    private static final class UiFrag {
        final String text;
        final int top;
        final int left;
        final int bottom;
        final int order;

        UiFrag(String text, int top, int left, int bottom, int order) {
            this.text = text;
            this.top = top;
            this.left = left;
            this.bottom = bottom;
            this.order = order;
        }
    }

    private static boolean childHasVisibleText(AccessibilityNodeInfo node) {
        if (node == null) return false;
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                CharSequence t = child.getText();
                if (t != null && cleanLine(t.toString()).length() > 0) return true;
            } finally {
                child.recycle();
            }
        }
        return false;
    }

    private static void collectFrags(AccessibilityNodeInfo node, List<UiFrag> out) {
        if (node == null) return;
        Rect r = new Rect();
        node.getBoundsInScreen(r);
        boolean visible = r.width() > 2 && r.height() > 2 && r.bottom > 0;
        CharSequence t = node.getText();
        String s = t != null ? cleanLine(t.toString()) : "";
        if (s.isEmpty()) {
            CharSequence d = node.getContentDescription();
            CharSequence cls = node.getClassName();
            String c = cls != null ? cls.toString() : "";
            boolean textish = c.contains("TextView") || c.endsWith(".View");
            boolean button = c.contains("Button");
            if (d != null && textish && !button) {
                s = cleanLine(d.toString());
            }
        }
        // Leaf text only — parent aggregates scramble wrapped AI Mode sentences.
        if (visible && !s.isEmpty() && !childHasVisibleText(node)) {
            out.add(new UiFrag(s, r.top, r.left, r.bottom, out.size()));
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                collectFrags(child, out);
            } finally {
                child.recycle();
            }
        }
    }

    /** Visual top-to-bottom lines. Short AI Mode fragments on one row become one line. */
    private static List<String> mergeFragsToLines(List<UiFrag> frags) {
        List<String> lines = new ArrayList<>();
        if (frags == null || frags.isEmpty()) return lines;
        List<UiFrag> ordered = new ArrayList<>(frags);
        ordered.sort((a, b) -> {
            int dy = Integer.compare(a.top, b.top);
            if (dy != 0) return dy;
            int dx = Integer.compare(a.left, b.left);
            return dx != 0 ? dx : Integer.compare(a.order, b.order);
        });
        StringBuilder row = new StringBuilder();
        int rowTop = Integer.MIN_VALUE;
        int rowBottom = Integer.MIN_VALUE;
        Set<String> seenFrag = new HashSet<>();
        for (UiFrag f : ordered) {
            String key = f.top + "|" + f.left + "|" + f.text;
            if (!seenFrag.add(key)) continue;
            boolean sameRow = row.length() > 0 && Math.abs(f.top - rowTop) <= 22;
            if (!sameRow) {
                if (row.length() > 0) lines.add(cleanLine(row.toString()));
                row.setLength(0);
                rowTop = f.top;
                rowBottom = f.bottom;
            } else {
                rowBottom = Math.max(rowBottom, f.bottom);
            }
            if (row.length() > 0) {
                char last = row.charAt(row.length() - 1);
                char first = f.text.charAt(0);
                if (last != ' ' && first != ' ' && first != '.' && first != ','
                        && first != ':' && first != ';' && first != ')' && first != '»') {
                    row.append(' ');
                }
            }
            row.append(f.text);
        }
        if (row.length() > 0) lines.add(cleanLine(row.toString()));
        return lines;
    }

    private static String extractAnswer(List<String> lines, String query) {
        // Start at the first line of THIS AI Mode reply — never a later block.
        int start = indexAfterThisAnswerHeader(lines, query);
        List<String> body = new ArrayList<>();
        boolean started = false;
        for (int i = Math.max(0, start); i < lines.size(); i++) {
            String s = cleanLine(lines.get(i));
            if (s.isEmpty()) continue;
            if (isAnswerHeader(s, query)) continue;
            if (isSectionStop(s)) {
                if (started) break;
                continue;
            }
            if (isUiChromeJunk(s)) continue;
            if (isFollowUpChip(s)) continue;
            if (looksLikeSourceCard(s)) continue;
            if (looksLikeCodeOrHtml(s)) continue;
            if (isMostlyUrl(s)) continue;
            body.add(s);
            started = true;
            if (body.size() >= TOP_LINES) break;
        }
        return topLeadSummary(body, query);
    }

    /** First content line after the query / «Ответ в режиме ИИ» header of THIS reply. */
    private static int indexAfterThisAnswerHeader(List<String> lines, String query) {
        if (lines == null || lines.isEmpty()) return 0;
        int header = -1;
        boolean inHeader = false;
        for (int i = 0; i < lines.size(); i++) {
            String s = cleanLine(lines.get(i));
            if (isAnswerHeader(s, query)) {
                // Only the first header cluster of THIS reply. A later status
                // line such as "Ответ от режима ИИ готов" must not move the start.
                if (header < 0 || inHeader) {
                    header = i;
                    inHeader = true;
                }
                continue;
            }
            if (inHeader) return header + 1;
        }
        if (header >= 0) return header + 1;
        // No header: first real prose after the AI Mode tabs, still from the top.
        for (int i = 0; i < lines.size(); i++) {
            String s = cleanLine(lines.get(i));
            if (s.isEmpty() || isUiChromeJunk(s) || isAnswerHeader(s, query)) continue;
            if (s.length() >= 12) return i;
        }
        return 0;
    }

    private static boolean isAnswerHeader(String s, String query) {
        if (s == null) return false;
        if (isQueryEcho(s, query)) return true;
        String l = s.toLowerCase(Locale.ROOT);
        return l.contains("исходный запрос")
                || l.contains("ответ в режиме ии")
                || l.contains("чат в режиме ии");
    }

    /** Leading summary of the newest reply: first ~5 prose lines / ~480 chars. */
    private static String topLeadSummary(List<String> body, String query) {
        if (body == null || body.isEmpty()) return "";
        StringBuilder out = new StringBuilder();
        int used = 0;
        for (String s : body) {
            if (TextUtils.isEmpty(s)) continue;
            if (out.length() > 0) out.append(' ');
            out.append(s);
            used++;
            if (used >= TOP_LINES || out.length() >= TOP_MAX_CHARS) break;
        }
        String s = stripQueryPrefix(out.toString().trim(), query);
        if (s.length() > TOP_MAX_CHARS) {
            // Cut on word boundary.
            int cut = TOP_MAX_CHARS;
            while (cut > TOP_MAX_CHARS - 40 && cut > 0 && s.charAt(cut - 1) != ' ') cut--;
            if (cut < 40) cut = TOP_MAX_CHARS;
            s = s.substring(0, Math.min(cut, s.length())).trim();
        }
        return s;
    }

    private static String finalizeAnswer(String text, String query) {
        if (text == null) return "";
        String s = stripQueryPrefix(text, query);
        s = URL_RE.matcher(s).replaceAll(" ");
        s = CITE_RE.matcher(s).replaceAll("");
        s = s.replaceAll("(?i)\\b(https?|www)\\b", " ");
        String[] parts = s.split("\\s+");
        StringBuilder out = new StringBuilder();
        for (String p : parts) {
            if (p.isEmpty()) continue;
            if (looksLikeCodeOrHtml(p)) continue;
            if (p.startsWith("{") || p.startsWith("}") || p.contains("</") || p.contains("/>")) continue;
            if (out.length() > 0) out.append(' ');
            out.append(p);
        }
        s = out.toString().replaceAll("\\s{2,}", " ").trim();
        s = s.replaceAll("(?i)\\s*(источники|sources|related questions?)\\s*$", "").trim();
        if (looksLikeCodeOrHtml(s) || isMostlyUrl(s)) return "";
        if (letterRatio(s) < 0.45f && s.length() > 40) return "";
        // Keep only the lead — never expand into a long essay on the watch.
        if (s.length() > TOP_MAX_CHARS) {
            int cut = TOP_MAX_CHARS;
            while (cut > TOP_MAX_CHARS - 40 && cut > 0 && s.charAt(cut - 1) != ' ') cut--;
            if (cut < 40) cut = Math.min(TOP_MAX_CHARS, s.length());
            s = s.substring(0, cut).trim();
        }
        return s;
    }

    private static float letterRatio(String s) {
        if (s == null || s.isEmpty()) return 0f;
        int letters = 0;
        int total = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (Character.isWhitespace(c)) continue;
            total++;
            if (Character.isLetter(c)) letters++;
        }
        return total == 0 ? 0f : (float) letters / (float) total;
    }

    private static String cleanLine(String line) {
        if (line == null) return "";
        return line.replace('\u00A0', ' ').replaceAll("\\s+", " ").trim();
    }

    private static boolean isSectionStop(String s) {
        String l = s.toLowerCase(Locale.ROOT);
        return l.equals("источники") || l.equals("sources") || l.startsWith("источник")
                || l.contains("похожие вопрос") || l.contains("люди также спрашивают")
                || l.contains("related question") || l.contains("people also ask")
                || l.contains("follow-up") || l.contains("уточняющ")
                || l.contains("explore more") || l.contains("keep exploring")
                || l.equals("ещё") || l.equals("еще") || l.equals("show more")
                || l.equals("показать ещё") || l.equals("показать еще")
                || l.contains("search labs") || l.contains("about this result")
                || l.contains("see more") || l.contains("посмотреть ещё");
    }

    private static boolean isFollowUpChip(String s) {
        return s.length() < 70 && s.endsWith("?");
    }

    private static boolean looksLikeSourceCard(String s) {
        String l = s.toLowerCase(Locale.ROOT);
        if (isMostlyUrl(s)) return true;
        if (s.length() < 90 && (l.contains(" · ") || l.contains(" • "))) {
            if (l.contains("wiki") || l.contains("youtube") || l.contains(".ru")
                    || l.contains(".com") || l.contains("дней") || l.contains("hours")
                    || l.contains("назад") || l.contains("ago") || l.contains("min")) {
                return true;
            }
        }
        return s.length() < 40 && l.matches("^\\d+\\s+\\S.*");
    }

    private static boolean isMostlyUrl(String s) {
        if (s == null || s.isEmpty()) return false;
        String l = s.toLowerCase(Locale.ROOT);
        if (l.startsWith("http://") || l.startsWith("https://") || l.startsWith("www.")) return true;
        String stripped = URL_RE.matcher(s).replaceAll("").trim();
        return stripped.length() < s.length() / 3 && URL_RE.matcher(s).find();
    }

    private static boolean looksLikeCodeOrHtml(String s) {
        if (s == null || s.isEmpty()) return false;
        if (CODE_RE.matcher(s).find()) return true;
        int symbols = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '<' || c == '>' || c == '{' || c == '}' || c == ';' || c == '=') symbols++;
        }
        return s.length() > 20 && symbols * 4 > s.length();
    }

    private static boolean isQueryEcho(String s, String query) {
        if (query == null || query.isEmpty() || s == null) return false;
        String ql = query.toLowerCase(Locale.ROOT).trim();
        String sl = s.toLowerCase(Locale.ROOT).trim();
        if (sl.equals(ql) || sl.equals(ql + "?")) return true;
        // Header line only — a later answer sentence may repeat the query.
        return sl.contains("исходный запрос") && sl.contains(ql);
    }

    private static String stripQueryPrefix(String text, String query) {
        if (text == null) return "";
        String out = text.trim();
        if (query != null && query.length() > 4) {
            String ql = query.toLowerCase(Locale.ROOT);
            String ol = out.toLowerCase(Locale.ROOT);
            if (ol.startsWith(ql)) {
                out = out.substring(query.length()).trim();
                while (out.startsWith("?") || out.startsWith("—") || out.startsWith("-")
                        || out.startsWith(":")) {
                    out = out.substring(1).trim();
                }
            }
        }
        return out.trim();
    }

    private static int scoreCandidate(String candidate, String query) {
        if (candidate == null) return 0;
        if (looksLikeCodeOrHtml(candidate) || isMostlyUrl(candidate)) return 0;
        int score = Math.min(candidate.length(), 900);
        float lr = letterRatio(candidate);
        if (lr < 0.45f) return 0;
        score += (int) (lr * 120);
        int cyr = 0;
        for (int i = 0; i < candidate.length(); i++) {
            char c = candidate.charAt(i);
            if (c >= 0x0400 && c <= 0x04FF) cyr++;
        }
        score += Math.min(100, cyr / 2);
        if (candidate.contains(".") || candidate.contains("!") || candidate.contains("?")) score += 30;
        score -= countJunkTokens(candidate) * 30;
        if (URL_RE.matcher(candidate).find()) score -= 80;
        return Math.max(0, score);
    }

    private static int countJunkTokens(String s) {
        if (s == null || s.isEmpty()) return 0;
        String[] parts = s.split("\\s+");
        int junk = 0;
        for (String p : parts) {
            if (isUiChromeJunk(p) || isSectionStop(p)) junk++;
        }
        return junk;
    }

    private static boolean isUiChromeJunk(String s) {
        if (s == null) return true;
        String l = s.toLowerCase(Locale.ROOT).trim();
        if (l.isEmpty()) return true;
        if (l.equals("google") || l.equals("search") || l.equals("поиск")
                || l.equals("chrome") || l.equals("меню") || l.equals("menu")
                || l.equals("ии") || l.equals("ai") || l.equals("все") || l.equals("all")) {
            return true;
        }
        if (l.contains("ai mode") || l.contains("режим ии") || l.contains("режим ai")) return true;
        if (l.contains("sign in") || l.contains("войти") || l.contains("аккаунт")) return true;
        if (l.contains("tools") || l.contains("инструмент") || l.contains("фильтр")) return true;
        if (l.contains("all results") || l.contains("все результаты") || l.contains("изображен")
                || l.contains("картинк") || l.contains("видео") || l.contains("новост")
                || l.contains("покупк") || l.contains("shopping") || l.contains("images")
                || l.contains("videos")) {
            return true;
        }
        if (l.contains("поделиться") || l.contains("share") || l.contains("копировать")
                || l.contains("copy") || l.contains("слушать") || l.contains("listen")
                || l.contains("like") || l.contains("dislike") || l.contains("нравится")
                || l.contains("не нравится") || l.contains("thumb") || l.contains("отправ")) {
            return l.length() < 40;
        }
        if (l.contains("источник") || l.contains("sources") || l.contains("ссылк")) {
            return l.length() < 80;
        }
        if (l.contains("похожие") || l.contains("related") || l.contains("также спрашивают")) {
            return true;
        }
        if (l.startsWith("http://") || l.startsWith("https://") || l.startsWith("www.")) return true;
        if (l.contains("google app") || l.contains("открыть в приложении")
                || l.equals("новый чат") || l.equals("new chat")) {
            return true;
        }
        if (l.contains("скопировать") || l.contains("персонализац")
                || l.contains("микрофон") || l.contains("загрузить изображ")
                || l.contains("история режима") || l.contains("создать временный")
                || l.contains("ответ от режима ии")) {
            return true;
        }
        return false;
    }
}
