package ru.cgb.aibt;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.os.Build;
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
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/**
 * PRIMARY: read Chrome AI Mode answer from the accessibility tree and deliver
 * to {@link MainActivity} for BLE A: — no clipboard, no Copy button, no user paste.
 */
public class ChromeAiAccessibilityService extends AccessibilityService {

    private static final long POLL_MS = 400;
    private static final long STABLE_MS = 2400;
    private static final int MIN_ANSWER_LEN = 40;
    private static final int MIN_EMIT_LEN = 48;

    private static final AtomicBoolean capturing = new AtomicBoolean(false);
    private static final AtomicBoolean delivered = new AtomicBoolean(false);
    private static final AtomicReference<String> pendingQuery = new AtomicReference<>("");
    private static final AtomicReference<String> lastEmitted = new AtomicReference<>("");
    private static volatile long lastChangeMs;
    private static volatile long captureStartedMs;
    private static volatile String bestCandidate = "";
    private static volatile int bestScore;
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

    public static void beginCapture(String query) {
        pendingQuery.set(query != null ? query.trim() : "");
        lastEmitted.set("");
        bestCandidate = "";
        bestScore = 0;
        delivered.set(false);
        captureStartedMs = System.currentTimeMillis();
        lastChangeMs = captureStartedMs;
        capturing.set(true);
        ChromeAiAccessibilityService svc = sInstance;
        if (svc != null) {
            svc.pollHandler.removeCallbacks(svc.pollRunnable);
            svc.pollHandler.postDelayed(svc.pollRunnable, 800);
        }
        MainActivity.onChromeCaptureProgress("читаю экран Chrome");
    }

    public static void endCapture() {
        capturing.set(false);
        pendingQuery.set("");
        ChromeAiAccessibilityService svc = sInstance;
        if (svc != null) {
            svc.pollHandler.removeCallbacks(svc.pollRunnable);
        }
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
        if (pkgCs != null) {
            String pkg = pkgCs.toString();
            if (!isGoogleUiPackage(pkg)) return;
        }
        scanAllWindows();
        tryEmitIfStable();
    }

    @Override
    public void onInterrupt() {
    }

    private void scanAllWindows() {
        Set<String> seen = new HashSet<>();
        List<String> lines = new ArrayList<>();

        AccessibilityNodeInfo active = getRootInActiveWindow();
        if (active != null) {
            try {
                collectLines(active, lines, seen);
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
                        collectLines(root, lines, seen);
                    } finally {
                        root.recycle();
                    }
                }
            }
        }

        if (lines.isEmpty()) return;
        String query = pendingQuery.get();
        String candidate = extractAnswer(lines, query);
        if (TextUtils.isEmpty(candidate) || candidate.length() < MIN_ANSWER_LEN) return;

        int score = scoreCandidate(candidate, query);
        long now = System.currentTimeMillis();
        if (score > bestScore
                || (score >= bestScore - 8 && candidate.length() > bestCandidate.length() + 20)) {
            bestScore = score;
            bestCandidate = candidate;
            lastChangeMs = now;
            MainActivity.onChromeCaptureProgress("читаю ответ · " + candidate.length() + " симв.");
        }
    }

    private void tryEmitIfStable() {
        if (delivered.get() || !capturing.get()) return;
        String emit = bestCandidate;
        if (TextUtils.isEmpty(emit) || emit.length() < MIN_EMIT_LEN) return;
        long now = System.currentTimeMillis();
        if (now - captureStartedMs < 2500) return;
        if (now - lastChangeMs < STABLE_MS) return;
        emitOnce(emit);
    }

    private void emitOnce(String text) {
        if (TextUtils.isEmpty(text)) return;
        String clean = text.trim();
        if (clean.length() < MIN_EMIT_LEN) return;
        if (!delivered.compareAndSet(false, true)) return;
        capturing.set(false);
        lastEmitted.set(clean);
        pollHandler.removeCallbacks(pollRunnable);
        // Direct to MainActivity → BLE. No clipboard. No Copy tap.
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

    private static void collectLines(AccessibilityNodeInfo node, List<String> lines, Set<String> seen) {
        if (node == null) return;
        CharSequence t = node.getText();
        if (t != null) {
            String s = cleanLine(t.toString());
            if (!s.isEmpty() && seen.add(s)) lines.add(s);
        }
        CharSequence d = node.getContentDescription();
        if (d != null) {
            String s = cleanLine(d.toString());
            if (!s.isEmpty() && (t == null || !s.equals(cleanLine(t.toString()))) && seen.add("d:" + s)) {
                // Skip pure button descriptions that are already junk.
                if (!isUiChromeJunk(s) && s.length() >= 12) lines.add(s);
            }
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                collectLines(child, lines, seen);
            } finally {
                child.recycle();
            }
        }
    }

    /**
     * Keep only the main AI answer body: drop chrome UI, stop before
     * Sources / Related / follow-up chips.
     */
    private static String extractAnswer(List<String> lines, String query) {
        List<String> body = new ArrayList<>();
        boolean started = false;

        for (String raw : lines) {
            String s = cleanLine(raw);
            if (s.isEmpty()) continue;
            if (isSectionStop(s)) {
                if (started && joinedLen(body) >= MIN_ANSWER_LEN) break;
                continue;
            }
            if (isUiChromeJunk(s)) continue;
            if (isQueryEcho(s, query)) continue;
            if (isFollowUpChip(s, query)) continue;
            if (looksLikeSourceCard(s)) continue;

            // Skip very short nav crumbs unless we already have body.
            if (!started && s.length() < 18) continue;

            body.add(s);
            started = true;
        }

        // Prefer the longest contiguous multi-sentence block.
        String joined = joinBody(body);
        String bestPara = longestParagraph(body);
        if (bestPara.length() >= MIN_ANSWER_LEN
                && bestPara.length() + 60 < joined.length()
                && countJunkTokens(joined) > 2) {
            return stripQueryPrefix(bestPara, query);
        }
        return stripQueryPrefix(joined, query);
    }

    private static String joinBody(List<String> body) {
        StringBuilder sb = new StringBuilder();
        for (String s : body) {
            if (sb.length() > 0) sb.append(' ');
            sb.append(s);
        }
        return sb.toString().trim();
    }

    private static int joinedLen(List<String> body) {
        int n = 0;
        for (String s : body) n += s.length();
        return n;
    }

    private static String longestParagraph(List<String> body) {
        String best = "";
        StringBuilder cur = new StringBuilder();
        for (String s : body) {
            // Soft break on short lines that look like headings.
            if (s.length() < 28 && !s.contains(".") && !s.contains(",") && Character.isUpperCase(s.charAt(0))) {
                if (cur.length() > best.length()) best = cur.toString().trim();
                cur.setLength(0);
                continue;
            }
            if (cur.length() > 0) cur.append(' ');
            cur.append(s);
        }
        if (cur.length() > best.length()) best = cur.toString().trim();
        return best;
    }

    private static String cleanLine(String line) {
        if (line == null) return "";
        return line.replace('\u00A0', ' ').replaceAll("\\s+", " ").trim();
    }

    /** Hard stop markers — everything after is not the answer. */
    private static boolean isSectionStop(String s) {
        String l = s.toLowerCase(Locale.ROOT);
        return l.equals("источники") || l.equals("sources") || l.startsWith("источник")
                || l.contains("похожие вопрос") || l.contains("люди также спрашивают")
                || l.contains("related question") || l.contains("people also ask")
                || l.contains("follow-up") || l.contains("уточняющ")
                || l.equals("ещё") || l.equals("еще") || l.equals("show more")
                || l.equals("показать ещё") || l.equals("показать еще")
                || l.contains("search labs") || l.contains("about this result");
    }

    private static boolean isFollowUpChip(String s, String query) {
        if (s.length() > 90) return false;
        String l = s.toLowerCase(Locale.ROOT);
        // Short question chips under the answer.
        if (s.endsWith("?") && s.length() < 70) {
            if (query != null && l.contains(query.toLowerCase(Locale.ROOT))) return true;
            // Typical follow-ups: short, interrogative, not the main essay.
            return true;
        }
        return false;
    }

    private static boolean looksLikeSourceCard(String s) {
        String l = s.toLowerCase(Locale.ROOT);
        if (l.startsWith("http://") || l.startsWith("https://") || l.startsWith("www.")) return true;
        // "Wikipedia · 3 days ago" style crumbs
        if (s.length() < 80 && (l.contains(" · ") || l.contains(" • "))
                && (l.contains("wiki") || l.contains("youtube") || l.contains(".ru")
                || l.contains(".com") || l.contains("дней") || l.contains("hours")
                || l.contains("назад"))) {
            return true;
        }
        return false;
    }

    private static boolean isQueryEcho(String s, String query) {
        if (query == null || query.isEmpty() || s == null) return false;
        String ql = query.toLowerCase(Locale.ROOT).trim();
        String sl = s.toLowerCase(Locale.ROOT).trim();
        if (sl.equals(ql) || sl.equals(ql + "?")) return true;
        return ql.length() > 10 && sl.contains(ql) && s.length() < query.length() + 20;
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
        int score = Math.min(candidate.length(), 900);
        if (query != null && !query.isEmpty()) {
            String ql = query.toLowerCase(Locale.ROOT);
            String cl = candidate.toLowerCase(Locale.ROOT);
            if (cl.equals(ql)) return 0;
        }
        int letters = 0;
        int cyr = 0;
        for (int i = 0; i < candidate.length(); i++) {
            char c = candidate.charAt(i);
            if (Character.isLetter(c)) {
                letters++;
                if (c >= 0x0400 && c <= 0x04FF) cyr++;
            }
        }
        score += Math.min(150, letters / 2);
        score += Math.min(80, cyr / 2);
        // Prefer prose with sentence punctuation.
        if (candidate.contains(".") || candidate.contains("。") || candidate.contains("!")) score += 40;
        score -= countJunkTokens(candidate) * 25;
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
        if (l.contains("ai mode") || l.contains("режим ии") || l.contains("режим ai")
                || l.contains("режим іи")) {
            return true;
        }
        if (l.contains("sign in") || l.contains("войти") || l.contains("аккаунт")
                || l.contains("account")) {
            return true;
        }
        if (l.contains("tools") || l.contains("инструмент") || l.contains("фильтр")) return true;
        if (l.contains("all results") || l.contains("все результаты") || l.contains("изображен")
                || l.contains("видео") || l.contains("новост") || l.contains("shopping")) {
            return true;
        }
        if (l.contains("поделиться") || l.contains("share") || l.contains("копировать")
                || l.contains("copy") || l.contains("слушать") || l.contains("listen")
                || l.contains("ещё варианты") || l.contains("more options")
                || l.contains("like") || l.contains("dislike") || l.contains("нравится")
                || l.contains("не нравится") || l.contains("thumb")) {
            return true;
        }
        if (l.contains("источник") || l.contains("sources") || l.contains("ссылк")) {
            return l.length() < 70;
        }
        if (l.contains("похожие") || l.contains("related") || l.contains("также спрашивают")) {
            return true;
        }
        if (l.startsWith("http://") || l.startsWith("https://")) return true;
        if (l.length() < 55 && (l.contains("cookie") || l.contains("принять")
                || l.contains("privacy") || l.contains("конфиденц"))) {
            return true;
        }
        if (l.contains("google app") || l.contains("открыть в приложении")
                || l.contains("open in app") || l.equals("новый чат") || l.equals("new chat")
                || l.contains("clear chat") || l.contains("очистить")) {
            return true;
        }
        if (l.equals("готово") || l.equals("done") || l.equals("отмена") || l.equals("cancel")) {
            return true;
        }
        // Lone tab labels
        if (l.length() <= 14 && (l.equals("web") || l.equals("images") || l.equals("news")
                || l.equals("maps") || l.equals("карты"))) {
            return true;
        }
        return false;
    }
}
