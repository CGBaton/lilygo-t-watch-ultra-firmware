package ru.cgb.aibt;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityWindowInfo;

import androidx.annotation.Nullable;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/**
 * PRIMARY path: when Chrome AI Mode finishes answering, extract text from the
 * accessibility tree, auto-copy it to the clipboard, and deliver to
 * {@link MainActivity} for BLE A: — no user long-press required.
 *
 * Manual «Отправить ответ на часы» remains a backup.
 */
public class ChromeAiAccessibilityService extends AccessibilityService {

    private static final long POLL_MS = 400;
    private static final long STABLE_MS = 2200;
    private static final int MIN_ANSWER_LEN = 24;
    private static final int MIN_EMIT_LEN = 32;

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
            scanAllWindows("poll");
            tryClickCopyControls();
            pollClipboard();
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
            svc.pollHandler.postDelayed(svc.pollRunnable, 600);
        }
        MainActivity.onChromeCaptureProgress("жду ответ Chrome (авто-копирование)");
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

    /** Best joined answer seen so far (may still be streaming). */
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
                    | AccessibilityEvent.TYPE_VIEW_SCROLLED
                    | AccessibilityEvent.TYPE_VIEW_CLICKED;
            info.feedbackType = AccessibilityServiceInfo.FEEDBACK_GENERIC;
            info.notificationTimeout = 80;
            // Do NOT restrict packageNames — AI Mode may live in Chrome or Google app.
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
            if (!isGoogleUiPackage(pkg) && !pkg.contains("webview")) {
                if (!pkg.contains("chrome") && !pkg.contains("google")
                        && !pkg.contains("searchbox")) {
                    return;
                }
            }
        }
        scanAllWindows("event");
        tryEmitIfStable();
    }

    @Override
    public void onInterrupt() {
    }

    private void scanAllWindows(String reason) {
        Set<String> seen = new HashSet<>();
        StringBuilder all = new StringBuilder();
        List<AccessibilityNodeInfo> textNodes = new ArrayList<>();

        AccessibilityNodeInfo active = getRootInActiveWindow();
        if (active != null) {
            try {
                collectText(active, all, seen, textNodes);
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
                        if (pkg != null && !isGoogleUiPackage(pkg.toString())) {
                            continue;
                        }
                        collectText(root, all, seen, textNodes);
                    } finally {
                        root.recycle();
                    }
                }
            }
        }

        String blob = all.toString().trim();
        recycleNodes(textNodes);
        if (blob.length() < MIN_ANSWER_LEN) return;

        String query = pendingQuery.get();
        String candidate = pickBestAnswer(blob, query);
        if (TextUtils.isEmpty(candidate) || candidate.length() < MIN_ANSWER_LEN) return;

        int score = scoreCandidate(candidate, query);
        long now = System.currentTimeMillis();
        if (score > bestScore
                || (score >= bestScore - 5 && candidate.length() > bestCandidate.length() + 12)) {
            bestScore = score;
            bestCandidate = candidate;
            lastChangeMs = now;
            if (candidate.length() >= MIN_EMIT_LEN) {
                MainActivity.onChromeCaptureProgress(
                        "читаю экран · " + candidate.length() + " симв.");
            }
        }
    }

    /** Tap visible Copy / Копировать controls in Chrome AI UI when present. */
    private void tryClickCopyControls() {
        if (delivered.get() || bestCandidate.length() < MIN_EMIT_LEN) return;
        long now = System.currentTimeMillis();
        if (now - captureStartedMs < 3500) return; // wait for answer to appear
        if (now - lastChangeMs > STABLE_MS + 500) {
            // Answer looks stable — try UI copy once-ish via node actions below in emit.
        }
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) return;
        try {
            clickCopyLike(root);
        } finally {
            root.recycle();
        }
    }

    private boolean clickCopyLike(AccessibilityNodeInfo node) {
        if (node == null) return false;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String label = ((t != null ? t.toString() : "") + " "
                + (d != null ? d.toString() : "")).toLowerCase(Locale.ROOT).trim();
        if ((label.equals("копировать") || label.equals("copy") || label.equals("copy text")
                || label.contains("копировать ответ") || label.equals("copy answer"))
                && node.isClickable()) {
            return node.performAction(AccessibilityNodeInfo.ACTION_CLICK);
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                if (clickCopyLike(child)) return true;
            } finally {
                child.recycle();
            }
        }
        return false;
    }

    private void pollClipboard() {
        try {
            ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm == null || !cm.hasPrimaryClip()) return;
            ClipData data = cm.getPrimaryClip();
            if (data == null || data.getItemCount() < 1) return;
            CharSequence cs = data.getItemAt(0).coerceToText(this);
            if (cs == null) return;
            String text = cs.toString().trim();
            if (text.length() < MIN_ANSWER_LEN) return;
            String q = pendingQuery.get();
            if (q != null && !q.isEmpty() && text.equalsIgnoreCase(q)) return;
            if (isUiChromeJunk(text) && text.length() < 80) return;
            if (text.length() >= MIN_EMIT_LEN) {
                int score = scoreCandidate(text, q) + 30;
                long now = System.currentTimeMillis();
                if (score >= bestScore) {
                    bestScore = score;
                    bestCandidate = text;
                    lastChangeMs = now;
                }
                // User or auto-copy landed in clipboard — accept if long enough.
                if (text.length() >= 40 && (q == null || !text.equalsIgnoreCase(q))) {
                    // Only emit clipboard if it looks like our answer (not unrelated clip).
                    if (bestCandidate.length() >= MIN_EMIT_LEN
                            || text.length() >= 60) {
                        emitOnce(text, "clipboard-auto");
                    }
                }
            }
        } catch (Exception ignored) {
        }
    }

    private void tryEmitIfStable() {
        if (delivered.get() || !capturing.get()) return;
        String emit = bestCandidate;
        if (TextUtils.isEmpty(emit) || emit.length() < MIN_EMIT_LEN) return;
        long now = System.currentTimeMillis();
        if (now - captureStartedMs < 2000) return;
        if (now - lastChangeMs < STABLE_MS) return;
        emitOnce(emit, "a11y-auto");
    }

    private void emitOnce(String text, String source) {
        if (TextUtils.isEmpty(text)) return;
        String clean = text.trim();
        if (clean.length() < MIN_EMIT_LEN) return;
        if (!delivered.compareAndSet(false, true)) return;
        capturing.set(false);
        lastEmitted.set(clean);
        pollHandler.removeCallbacks(pollRunnable);

        // Auto-copy: put answer on clipboard (AccessibilityService may set clip).
        autoCopyToClipboard(clean);
        // Also try selecting/copying the on-screen node that matches.
        tryNodeCopy(clean);

        MainActivity.onChromeCaptureProgress("ответ пойман · авто");
        MainActivity.deliverChromeAiAnswer(clean, source);
    }

    private void autoCopyToClipboard(String text) {
        try {
            ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm == null) return;
            cm.setPrimaryClip(ClipData.newPlainText("CGB AI", text));
            MainActivity.onChromeCaptureProgress("авто-копирование OK · " + text.length());
        } catch (Exception e) {
            // Still deliver via a11y text even if clip set fails.
        }
    }

    private void tryNodeCopy(String answer) {
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) return;
        try {
            AccessibilityNodeInfo best = findBestTextNode(root, answer);
            if (best == null) return;
            try {
                if (best.isLongClickable()) {
                    best.performAction(AccessibilityNodeInfo.ACTION_LONG_CLICK);
                }
                // Select all text in editable/text node when possible.
                Bundle args = new Bundle();
                CharSequence t = best.getText();
                if (t != null && t.length() > 0) {
                    args.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, 0);
                    args.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, t.length());
                    best.performAction(AccessibilityNodeInfo.ACTION_SET_SELECTION, args);
                }
                best.performAction(AccessibilityNodeInfo.ACTION_COPY);
            } finally {
                best.recycle();
            }
        } catch (Exception ignored) {
        } finally {
            root.recycle();
        }
    }

    @Nullable
    private AccessibilityNodeInfo findBestTextNode(AccessibilityNodeInfo node, String answer) {
        if (node == null || answer == null) return null;
        AccessibilityNodeInfo best = null;
        int bestLen = 0;
        CharSequence t = node.getText();
        if (t != null) {
            String s = t.toString().trim();
            if (s.length() >= 20 && !isUiChromeJunk(s)
                    && (answer.contains(s) || s.contains(answer.substring(0, Math.min(40, answer.length()))))) {
                best = AccessibilityNodeInfo.obtain(node);
                bestLen = s.length();
            }
        }
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                AccessibilityNodeInfo cand = findBestTextNode(child, answer);
                if (cand != null) {
                    CharSequence ct = cand.getText();
                    int len = ct != null ? ct.length() : 0;
                    if (len > bestLen) {
                        if (best != null) best.recycle();
                        best = cand;
                        bestLen = len;
                    } else {
                        cand.recycle();
                    }
                }
            } finally {
                child.recycle();
            }
        }
        return best;
    }

    private static void recycleNodes(List<AccessibilityNodeInfo> nodes) {
        if (nodes == null) return;
        for (AccessibilityNodeInfo n : nodes) {
            try {
                if (n != null) n.recycle();
            } catch (Exception ignored) {
            }
        }
        nodes.clear();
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
                || p.contains("googlequicksearchbox")
                || p.contains("webview");
    }

    private static void collectText(AccessibilityNodeInfo node, StringBuilder out,
                                    Set<String> seen, List<AccessibilityNodeInfo> textNodes) {
        if (node == null) return;
        appendNodeText(node, out, seen);
        int n = node.getChildCount();
        for (int i = 0; i < n; i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try {
                collectText(child, out, seen, textNodes);
            } finally {
                child.recycle();
            }
        }
    }

    private static void appendNodeText(AccessibilityNodeInfo node, StringBuilder out, Set<String> seen) {
        CharSequence t = node.getText();
        if (t != null) {
            String s = t.toString().trim();
            if (!s.isEmpty() && seen.add("t:" + s)) {
                if (out.length() > 0) out.append('\n');
                out.append(s);
            }
        }
        CharSequence d = node.getContentDescription();
        if (d != null) {
            String s = d.toString().trim();
            if (!s.isEmpty() && seen.add("d:" + s)) {
                if (t == null || !s.equals(t.toString().trim())) {
                    if (out.length() > 0) out.append('\n');
                    out.append(s);
                }
            }
        }
        if (Build.VERSION.SDK_INT >= 26) {
            CharSequence hint = node.getHintText();
            if (hint != null) {
                String s = hint.toString().trim();
                if (!s.isEmpty() && s.length() > 20 && seen.add("h:" + s)) {
                    if (out.length() > 0) out.append('\n');
                    out.append(s);
                }
            }
        }
    }

    private static String pickBestAnswer(String blob, String query) {
        String[] lines = blob.split("\\n+");
        StringBuilder multi = new StringBuilder();
        String bestBlock = "";
        StringBuilder current = new StringBuilder();

        for (String line : lines) {
            String s = cleanLine(line);
            if (s.isEmpty()) continue;
            if (isUiChromeJunk(s)) {
                if (current.length() > bestBlock.length()) {
                    bestBlock = current.toString().trim();
                }
                current.setLength(0);
                continue;
            }
            if (isQueryEcho(s, query)) continue;
            if (current.length() > 0) current.append(' ');
            current.append(s);
            if (multi.length() > 0) multi.append(' ');
            multi.append(s);
        }
        if (current.length() > bestBlock.length()) {
            bestBlock = current.toString().trim();
        }

        String joined = multi.toString().trim();
        if (bestBlock.length() >= MIN_ANSWER_LEN
                && bestBlock.length() + 40 < joined.length()
                && countJunkRatio(joined) > 0.25) {
            return stripQueryPrefix(bestBlock, query);
        }
        String pick = joined.length() >= bestBlock.length() ? joined : bestBlock;
        return stripQueryPrefix(pick, query);
    }

    private static String cleanLine(String line) {
        if (line == null) return "";
        return line.replace('\u00A0', ' ').replaceAll("\\s+", " ").trim();
    }

    private static boolean isQueryEcho(String s, String query) {
        if (query == null || query.isEmpty() || s == null) return false;
        String ql = query.toLowerCase(Locale.ROOT).trim();
        String sl = s.toLowerCase(Locale.ROOT).trim();
        if (sl.equals(ql)) return true;
        if (ql.length() > 8 && sl.equals(ql + "?")) return true;
        return ql.length() > 12 && sl.contains(ql) && s.length() < query.length() + 24;
    }

    private static String stripQueryPrefix(String text, String query) {
        if (text == null) return "";
        String out = text.trim();
        if (query != null && query.length() > 4) {
            String ql = query.toLowerCase(Locale.ROOT);
            String ol = out.toLowerCase(Locale.ROOT);
            if (ol.startsWith(ql)) {
                out = out.substring(query.length()).trim();
                if (out.startsWith("?") || out.startsWith("—") || out.startsWith("-")) {
                    out = out.substring(1).trim();
                }
            }
        }
        return out.trim();
    }

    private static int scoreCandidate(String candidate, String query) {
        if (candidate == null) return 0;
        int score = Math.min(candidate.length(), 800);
        if (query != null && !query.isEmpty()) {
            String ql = query.toLowerCase(Locale.ROOT);
            String cl = candidate.toLowerCase(Locale.ROOT);
            if (cl.equals(ql)) return 0;
            if (cl.contains(ql) && candidate.length() < query.length() + 40) return 10;
        }
        int letters = 0;
        for (int i = 0; i < candidate.length(); i++) {
            if (Character.isLetter(candidate.charAt(i))) letters++;
        }
        score += Math.min(120, letters / 2);
        if (countJunkRatio(candidate) > 0.3) score /= 2;
        return score;
    }

    private static double countJunkRatio(String s) {
        if (s == null || s.isEmpty()) return 1;
        String[] parts = s.split("\\s+");
        int junk = 0;
        for (String p : parts) {
            if (isUiChromeJunk(p)) junk++;
        }
        return (double) junk / Math.max(1, parts.length);
    }

    private static boolean isUiChromeJunk(String s) {
        if (s == null) return true;
        String l = s.toLowerCase(Locale.ROOT).trim();
        if (l.isEmpty()) return true;
        if (l.equals("google") || l.equals("search") || l.equals("поиск")
                || l.equals("chrome") || l.equals("меню") || l.equals("menu")) {
            return true;
        }
        if (l.contains("ai mode") || l.contains("режим ии") || l.contains("режим іи")
                || l.contains("режим ai")) {
            return true;
        }
        if (l.contains("sign in") || l.contains("войти") || l.contains("аккаунт")) return true;
        if (l.contains("tools") || l.contains("инструмент")) return true;
        if (l.contains("all results") || l.contains("все результаты")) return true;
        if (l.contains("related") || l.contains("похожие вопрос")
                || l.contains("люди также спрашивают")) {
            return true;
        }
        if (l.contains("sources") || l.contains("источник") || l.contains("ссылки")) {
            return l.length() < 60;
        }
        if (l.contains("share") || l.contains("поделиться") || l.contains("копировать")
                || l.contains("copy link") || l.contains("слушать") || l.contains("listen")) {
            return l.length() < 40;
        }
        if (l.startsWith("http://") || l.startsWith("https://")) return true;
        if (l.length() < 50 && (l.contains("cookie") || l.contains("принять")
                || l.contains("privacy"))) {
            return true;
        }
        if (l.contains("google app") || l.contains("открыть в приложении")) return true;
        if (l.equals("ии") || l.equals("ai") || l.equals("новый чат") || l.equals("new chat")) {
            return true;
        }
        return false;
    }
}
