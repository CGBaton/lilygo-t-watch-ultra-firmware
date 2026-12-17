package ru.cgb.aibt;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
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
 * Sticky Chrome AI Mode session: type watch questions into the already-open
 * AI chat input, wait for a new answer, deliver to MainActivity for BLE A:.
 * Does not open a new search URL per question.
 */
public class ChromeAiAccessibilityService extends AccessibilityService {

    private static final long POLL_MS = 350;
    private static final long STABLE_MS = 2800;
    private static final long MIN_WAIT_MS = 4000;
    private static final int MIN_ANSWER_LEN = 50;
    private static final int MIN_EMIT_LEN = 55;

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
    /** True if Chrome AI Mode composer (editable input) is visible. */
    public static boolean hasChatInput() {
        ChromeAiAccessibilityService svc = sInstance;
        if (svc == null) return false;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        svc.pollHandler.post(() -> {
            try {
                AccessibilityNodeInfo root = svc.getRootInActiveWindow();
                if (root == null) root = svc.findChromeRoot();
                if (root == null) return;
                try {
                    AccessibilityNodeInfo input = svc.findChatInput(root);
                    if (input != null) {
                        ok.set(true);
                        input.recycle();
                    }
                } finally {
                    root.recycle();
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
                AccessibilityNodeInfo root = svc.getRootInActiveWindow();
                if (root == null) root = svc.findChromeRoot();
                if (root == null) return;
                try {
                    ok.set(svc.clickAiModeEntry(root));
                } finally {
                    root.recycle();
                }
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
        MainActivity.onChromeCaptureProgress("жду новый ответ в чате");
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
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) {
            // Try any Chrome window.
            root = findChromeRoot();
        }
        if (root == null) return false;
        try {
            AccessibilityNodeInfo input = findChatInput(root);
            if (input == null) return false;
            try {
                input.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
                input.performAction(AccessibilityNodeInfo.ACTION_CLICK);
                Bundle args = new Bundle();
                args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, query);
                boolean set = input.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
                if (!set) {
                    // Fallback: paste-like via clipboard is avoided; try focus + set again.
                    input.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
                    set = input.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
                }
                if (!set) return false;

                // Prefer clicking Send; else IME Enter on the input.
                boolean sent = clickSendNear(root) || clickSendNear(input);
                if (!sent && Build.VERSION.SDK_INT >= 30) {
                    sent = input.performAction(
                            AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.getId());
                }
                if (!sent) {
                    // Last resort: look for clickable parent send icon after set text.
                    sent = clickSendNear(getRootInActiveWindow());
                }
                MainActivity.onChromeCaptureProgress(sent
                        ? "вопрос отправлен в чат"
                        : "текст введён — нажмите Отправить в Chrome");
                return true; // text is in the field even if send click missed
            } finally {
                input.recycle();
            }
        } finally {
            root.recycle();
        }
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

    /** Prefer bottom-most editable field (chat composer). */
    private AccessibilityNodeInfo findChatInput(AccessibilityNodeInfo root) {
        List<AccessibilityNodeInfo> edits = new ArrayList<>();
        collectEditables(root, edits);
        if (edits.isEmpty()) return null;

        AccessibilityNodeInfo best = null;
        int bestBottom = -1;
        int bestScore = -1;
        for (AccessibilityNodeInfo n : edits) {
            int sc = scoreInput(n);
            Rect r = new Rect();
            n.getBoundsInScreen(r);
            int bottom = r.bottom;
            if (sc > bestScore || (sc == bestScore && bottom > bestBottom)) {
                if (best != null) best.recycle();
                best = AccessibilityNodeInfo.obtain(n);
                bestScore = sc;
                bestBottom = bottom;
            }
        }
        for (AccessibilityNodeInfo n : edits) n.recycle();
        return best;
    }

    private static int scoreInput(AccessibilityNodeInfo n) {
        int sc = 10;
        if (n.isEditable()) sc += 20;
        if (n.isFocused()) sc += 15;
        CharSequence h = null;
        if (Build.VERSION.SDK_INT >= 26) h = n.getHintText();
        CharSequence t = n.getText();
        CharSequence d = n.getContentDescription();
        String blob = ((h != null ? h : "") + " " + (t != null ? t : "") + " "
                + (d != null ? d : "")).toLowerCase(Locale.ROOT);
        if (blob.contains("ask") || blob.contains("спрос") || blob.contains("сообщен")
                || blob.contains("message") || blob.contains("prompt")
                || blob.contains("ии") || blob.contains("ai") || blob.contains("писать")) {
            sc += 25;
        }
        // Address bar / URL field — reject.
        if (blob.contains("address") || blob.contains("url") || blob.contains("поиск google")
                || blob.contains("search google") || blob.contains("omnibox")) {
            sc -= 100;
        }
        Rect r = new Rect();
        n.getBoundsInScreen(r);
        // Prefer lower on screen (composer).
        sc += Math.min(40, r.bottom / 40);
        return sc;
    }

    private static void collectEditables(AccessibilityNodeInfo node, List<AccessibilityNodeInfo> out) {
        if (node == null) return;
        if (node.isEditable() || (node.getClassName() != null
                && node.getClassName().toString().toLowerCase(Locale.ROOT).contains("edittext"))) {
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

    private boolean clickSendNear(AccessibilityNodeInfo root) {
        if (root == null) return false;
        AccessibilityNodeInfo send = findSendButton(root);
        if (send == null) return false;
        try {
            AccessibilityNodeInfo clickable = send;
            while (clickable != null && !clickable.isClickable()) {
                AccessibilityNodeInfo p = clickable.getParent();
                if (clickable != send) clickable.recycle();
                clickable = p;
            }
            if (clickable != null && clickable.isClickable()) {
                boolean ok = clickable.performAction(AccessibilityNodeInfo.ACTION_CLICK);
                if (clickable != send) clickable.recycle();
                return ok;
            }
            return send.performAction(AccessibilityNodeInfo.ACTION_CLICK);
        } finally {
            send.recycle();
        }
    }

    private AccessibilityNodeInfo findSendButton(AccessibilityNodeInfo node) {
        if (node == null) return null;
        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String label = ((t != null ? t : "") + " " + (d != null ? d : ""))
                .toLowerCase(Locale.ROOT).trim();
        if (label.equals("send") || label.equals("отправить") || label.equals("submit")
                || label.contains("send message") || label.contains("отправить сообщ")
                || label.equals("arrow forward") || label.contains("отправ")) {
            return AccessibilityNodeInfo.obtain(node);
        }
        // Material send icon often has empty text but is clickable ImageButton near input.
        if (node.isClickable() && node.getClassName() != null) {
            String cls = node.getClassName().toString().toLowerCase(Locale.ROOT);
            if ((cls.contains("imagebutton") || cls.contains("button"))
                    && (label.contains("send") || label.contains("отправ")
                    || label.contains("arrow"))) {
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
        candidate = finalizeAnswer(candidate, query);
        if (TextUtils.isEmpty(candidate) || candidate.length() < MIN_ANSWER_LEN) return;
        if (isStaleOrBaseline(candidate)) return;

        int score = scoreCandidate(candidate, query);
        if (score < 40) return;

        long now = System.currentTimeMillis();
        if (score > bestScore
                || (score >= bestScore - 8 && candidate.length() > bestCandidate.length() + 24)) {
            bestScore = score;
            bestCandidate = candidate;
            lastChangeMs = now;
            sawNewContent = true;
            MainActivity.onChromeCaptureProgress("читаю ответ · " + candidate.length() + " симв.");
        }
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

    private static void collectLines(AccessibilityNodeInfo node, List<String> lines, Set<String> seen) {
        if (node == null) return;
        CharSequence t = node.getText();
        if (t != null) {
            String s = cleanLine(t.toString());
            if (!s.isEmpty() && seen.add(s)) lines.add(s);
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
            if (isFollowUpChip(s)) continue;
            if (looksLikeSourceCard(s)) continue;
            if (looksLikeCodeOrHtml(s)) continue;
            if (isMostlyUrl(s)) continue;
            if (!started && s.length() < 22) continue;
            body.add(s);
            started = true;
        }
        String bestPara = longestProseBlock(body);
        String joined = joinBody(body);
        if (bestPara.length() >= MIN_ANSWER_LEN) {
            if (joined.length() > bestPara.length() + 80) {
                return stripQueryPrefix(bestPara, query);
            }
            if (letterRatio(bestPara) >= letterRatio(joined) - 0.05f) {
                return stripQueryPrefix(bestPara, query);
            }
        }
        return stripQueryPrefix(joined, query);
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
        return s;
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

    private static String longestProseBlock(List<String> body) {
        String best = "";
        StringBuilder cur = new StringBuilder();
        for (String s : body) {
            boolean breakHere = false;
            if (s.length() < 30 && !s.contains(".") && !s.contains(",") && !s.contains("!")) {
                breakHere = true;
            }
            if (letterRatio(s) < 0.4f) breakHere = true;
            if (breakHere) {
                if (cur.length() > best.length() && letterRatio(cur.toString()) >= 0.5f) {
                    best = cur.toString().trim();
                }
                cur.setLength(0);
                continue;
            }
            if (cur.length() > 0) cur.append(' ');
            cur.append(s);
        }
        if (cur.length() > best.length() && letterRatio(cur.toString()) >= 0.5f) {
            best = cur.toString().trim();
        }
        return best;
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
                || l.contains("видео") || l.contains("новост") || l.contains("shopping")) {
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
        return false;
    }
}
