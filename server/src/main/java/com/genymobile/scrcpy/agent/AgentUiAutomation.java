package com.genymobile.scrcpy.agent;

import com.genymobile.scrcpy.control.DeviceMessage;
import com.genymobile.scrcpy.control.DeviceMessageSender;
import com.genymobile.scrcpy.util.Ln;

import android.app.UiAutomation;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.util.SparseArray;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityWindowInfo;

import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.List;

/**
 * Lazy warm UiAutomation holder inside scrcpy-server.
 *
 * Avoids spawning `uiautomator dump` (2.2s - 11.5s) by keeping a single
 * UiAutomation connection alive on a dedicated HandlerThread.
 *
 * Strictly lazy: UiAutomation is only connected when the first agent UI command
 * arrives, so normal scrcpy sessions (and external UIAutomator2 clients) are
 * completely unaffected.
 */
public final class AgentUiAutomation {

    public static final int FLAG_OK = 1;
    public static final int FLAG_SPARSE = 2;
    public static final int FLAG_TRUNCATED = 4;

    private static final int FLAG_DONT_SUPPRESS_ACCESSIBILITY_SERVICES = 1;

    private static final int NODE_CLICKABLE = 1;
    private static final int NODE_SCROLLABLE = 2;
    private static final int NODE_EDITABLE = 4;
    private static final int NODE_CHECKABLE = 8;
    private static final int NODE_CHECKED = 16;
    private static final int NODE_FOCUSED = 32;
    private static final int NODE_ENABLED = 64;

    private static final int MAX_JSON_BYTES = (1 << 18) - 32;

    private final DeviceMessageSender sender;
    private HandlerThread handlerThread;
    private UiAutomation uiAutomation;
    private boolean connectAttempted;
    private String lastPkg = "";
    private String lastActivity = "";

    public static final class DumpResult {
        public final int flags;
        public final int elapsedMs;
        public final byte[] jsonUtf8;

        DumpResult(int flags, int elapsedMs, byte[] jsonUtf8) {
            this.flags = flags;
            this.elapsedMs = elapsedMs;
            this.jsonUtf8 = jsonUtf8;
        }
    }

    public AgentUiAutomation(DeviceMessageSender sender) {
        this.sender = sender;
    }

    private synchronized boolean ensureConnected() {
        if (uiAutomation != null) {
            return true;
        }
        if (connectAttempted) {
            return false;
        }
        connectAttempted = true;

        try {
            handlerThread = new HandlerThread("scrcpy-agent-uia");
            handlerThread.start();
            Looper looper = handlerThread.getLooper();

            Class<?> connClass = Class.forName("android.app.UiAutomationConnection");
            Class<?> iConnClass = Class.forName("android.app.IUiAutomationConnection");
            Object connection = connClass.getDeclaredConstructor().newInstance();

            Constructor<UiAutomation> ctor = UiAutomation.class.getDeclaredConstructor(Looper.class, iConnClass);
            ctor.setAccessible(true);
            UiAutomation ua = ctor.newInstance(looper, connection);

            if (Build.VERSION.SDK_INT >= 24) {
                try {
                    Method connectFlags = UiAutomation.class.getDeclaredMethod("connect", int.class);
                    connectFlags.invoke(ua, FLAG_DONT_SUPPRESS_ACCESSIBILITY_SERVICES);
                } catch (NoSuchMethodException e) {
                    ua.getClass().getDeclaredMethod("connect").invoke(ua);
                }
            } else {
                ua.getClass().getDeclaredMethod("connect").invoke(ua);
            }

            if (sender != null) {
                ua.setOnAccessibilityEventListener(event -> {
                    if (event == null || event.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) {
                        return;
                    }
                    CharSequence pkgCs = event.getPackageName();
                    CharSequence clsCs = event.getClassName();
                    String pkg = pkgCs != null ? pkgCs.toString() : "";
                    String cls = clsCs != null ? clsCs.toString() : "";
                    if (pkg.isEmpty()) {
                        return;
                    }
                    synchronized (this) {
                        if (pkg.equals(lastPkg) && cls.equals(lastActivity)) {
                            return;
                        }
                        lastPkg = pkg;
                        lastActivity = cls;
                    }
                    sender.send(DeviceMessage.createForegroundChanged(pkg, cls));
                });
            }

            uiAutomation = ua;
            Ln.i("Agent warm UiAutomation connected");
            return true;
        } catch (Throwable t) {
            Ln.e("Failed to connect warm UiAutomation", t);
            close();
            return false;
        }
    }

    public synchronized void close() {
        if (uiAutomation != null) {
            try {
                uiAutomation.getClass().getDeclaredMethod("disconnect").invoke(uiAutomation);
            } catch (Throwable t) {
                Ln.d("UiAutomation disconnect warning: " + t.getMessage());
            }
            uiAutomation = null;
        }
        if (handlerThread != null) {
            handlerThread.quitSafely();
            handlerThread = null;
        }
    }

    private AccessibilityNodeInfo getRootForDisplay(int targetDisplayId) {
        if (targetDisplayId <= 0) {
            AccessibilityNodeInfo active = uiAutomation.getRootInActiveWindow();
            if (active != null) {
                return active;
            }
        }
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                SparseArray<List<AccessibilityWindowInfo>> all = uiAutomation.getWindowsOnAllDisplays();
                if (all != null) {
                    List<AccessibilityWindowInfo> wins = all.get(targetDisplayId);
                    if (wins != null && !wins.isEmpty()) {
                        AccessibilityWindowInfo fallback = null;
                        for (AccessibilityWindowInfo w : wins) {
                            if (w == null) {
                                continue;
                            }
                            if (w.getType() == AccessibilityWindowInfo.TYPE_APPLICATION) {
                                if (w.isFocused() || w.isActive()) {
                                    AccessibilityNodeInfo r = w.getRoot();
                                    if (r != null) {
                                        return r;
                                    }
                                }
                                if (fallback == null) {
                                    fallback = w;
                                }
                            }
                        }
                        if (fallback != null) {
                            AccessibilityNodeInfo r = fallback.getRoot();
                            if (r != null) {
                                return r;
                            }
                        }
                        for (AccessibilityWindowInfo w : wins) {
                            if (w != null) {
                                AccessibilityNodeInfo r = w.getRoot();
                                if (r != null) {
                                    return r;
                                }
                            }
                        }
                    }
                }
            } catch (Throwable t) {
                Ln.d("getWindowsOnAllDisplays warning: " + t.getMessage());
            }
        }
        return targetDisplayId <= 0 ? uiAutomation.getRootInActiveWindow() : null;
    }

    public DumpResult dumpUiTree(int maxNodes, int maxDepth, boolean includeInvisible) {
        return dumpUiTree(maxNodes, maxDepth, includeInvisible, 0);
    }

    public DumpResult dumpUiTree(int maxNodes, int maxDepth, boolean includeInvisible, int targetDisplayId) {
        long t0 = SystemClock.elapsedRealtime();
        if (maxNodes <= 0) {
            maxNodes = 250;
        }
        if (maxNodes > 1000) {
            maxNodes = 1000;
        }
        if (maxDepth <= 0) {
            maxDepth = 20;
        }

        if (!ensureConnected()) {
            byte[] err = "{\"error\":\"UIA_CONNECT_FAILED\",\"nodes\":[]}".getBytes(StandardCharsets.UTF_8);
            return new DumpResult(FLAG_SPARSE, (int) (SystemClock.elapsedRealtime() - t0), err);
        }

        AccessibilityNodeInfo root = getRootForDisplay(targetDisplayId);
        if (root == null) {
            byte[] empty = ("{\"pkg\":\"\",\"display_id\":" + targetDisplayId
                    + ",\"sparse\":true,\"truncated\":false,\"count\":0,\"nodes\":[]}")
                    .getBytes(StandardCharsets.UTF_8);
            return new DumpResult(FLAG_OK | FLAG_SPARSE, (int) (SystemClock.elapsedRealtime() - t0), empty);
        }

        String pkg = root.getPackageName() != null ? root.getPackageName().toString() : "";
        StringBuilder nodesJson = new StringBuilder(4096);
        nodesJson.append('[');
        int[] state = new int[4]; // [count, truncated, composeHits, ridCount]
        Rect rect = new Rect();

        try {
            walkNode(root, 0, maxDepth, maxNodes, includeInvisible, rect, state, nodesJson);
        } finally {
            safeRecycle(root);
        }
        nodesJson.append(']');

        int count = state[0];
        boolean truncated = state[1] != 0;
        boolean likelyCompose = state[2] > 0;
        int ridCount = state[3];
        boolean sparse = count <= 2;
        int elapsedMs = (int) (SystemClock.elapsedRealtime() - t0);

        StringBuilder out = new StringBuilder(nodesJson.length() + 192);
        out.append("{\"pkg\":");
        appendJsonString(out, pkg);
        out.append(",\"display_id\":").append(targetDisplayId);
        out.append(",\"sparse\":").append(sparse);
        out.append(",\"truncated\":").append(truncated);
        out.append(",\"count\":").append(count);
        out.append(",\"rid_count\":").append(ridCount);
        out.append(",\"likely_compose\":").append(likelyCompose);
        out.append(",\"elapsed_ms\":").append(elapsedMs);
        out.append(",\"nodes\":").append(nodesJson);
        out.append('}');

        byte[] raw = out.toString().getBytes(StandardCharsets.UTF_8);
        if (raw.length > MAX_JSON_BYTES) {
            truncated = true;
            String fallback = "{\"pkg\":" + quoteJson(pkg)
                    + ",\"display_id\":" + targetDisplayId
                    + ",\"sparse\":false,\"truncated\":true,\"count\":" + count
                    + ",\"elapsed_ms\":" + elapsedMs + ",\"nodes\":[]}";
            raw = fallback.getBytes(StandardCharsets.UTF_8);
        }

        int flags = FLAG_OK;
        if (sparse) {
            flags |= FLAG_SPARSE;
        }
        if (truncated) {
            flags |= FLAG_TRUNCATED;
        }
        return new DumpResult(flags, elapsedMs, raw);
    }

    private void walkNode(AccessibilityNodeInfo node,
                          int depth,
                          int maxDepth,
                          int maxNodes,
                          boolean includeInvisible,
                          Rect rect,
                          int[] state,
                          StringBuilder out) {
        if (node == null) {
            return;
        }
        if (state[0] >= maxNodes || depth > maxDepth || out.length() > MAX_JSON_BYTES - 512) {
            state[1] = 1;
            return;
        }

        boolean visible = node.isVisibleToUser();
        if (!includeInvisible && !visible) {
            return;
        }

        node.getBoundsInScreen(rect);
        CharSequence textCs = node.getText();
        CharSequence descCs = node.getContentDescription();
        String text = textCs != null ? textCs.toString() : "";
        String desc = descCs != null ? descCs.toString() : "";
        String rid = node.getViewIdResourceName() != null ? node.getViewIdResourceName() : "";
        String fullCls = node.getClassName() != null ? node.getClassName().toString() : "";
        String cls = shortClassName(fullCls);

        if (fullCls.contains("ComposeView") || fullCls.contains("androidx.compose")) {
            state[2]++;
        }
        if (!rid.isEmpty()) {
            state[3]++;
        }

        int flags = 0;
        if (node.isClickable()) {
            flags |= NODE_CLICKABLE;
        }
        if (node.isScrollable()) {
            flags |= NODE_SCROLLABLE;
        }
        if (node.isEditable()) {
            flags |= NODE_EDITABLE;
        }
        if (node.isCheckable()) {
            flags |= NODE_CHECKABLE;
        }
        if (node.isChecked()) {
            flags |= NODE_CHECKED;
        }
        if (node.isFocused()) {
            flags |= NODE_FOCUSED;
        }
        if (node.isEnabled()) {
            flags |= NODE_ENABLED;
        }

        boolean hasBounds = rect.right > rect.left && rect.bottom > rect.top;
        boolean meaningful = hasBounds && (!text.isEmpty() || !desc.isEmpty() || !rid.isEmpty()
                || (flags & (NODE_CLICKABLE | NODE_EDITABLE | NODE_SCROLLABLE | NODE_CHECKABLE)) != 0);

        if (meaningful) {
            if (state[0] > 0) {
                out.append(',');
            }
            out.append('[').append(state[0]).append(',');
            appendJsonString(out, truncate(text, 120));
            out.append(',');
            appendJsonString(out, truncate(desc, 120));
            out.append(',');
            appendJsonString(out, shortRid(rid));
            out.append(',');
            appendJsonString(out, cls);
            out.append(",[").append(rect.left).append(',').append(rect.top)
                    .append(',').append(rect.right).append(',').append(rect.bottom).append("],");
            out.append(flags).append(']');
            state[0]++;
        }

        int childCount = node.getChildCount();
        for (int i = 0; i < childCount; ++i) {
            if (state[0] >= maxNodes) {
                state[1] = 1;
                break;
            }
            AccessibilityNodeInfo child = node.getChild(i);
            if (child != null) {
                try {
                    walkNode(child, depth + 1, maxDepth, maxNodes, includeInvisible, rect, state, out);
                } finally {
                    safeRecycle(child);
                }
            }
        }
    }

    public boolean replaceFocusedText(String text) {
        return replaceFocusedText(text, 0);
    }

    public boolean replaceFocusedText(String text, int targetDisplayId) {
        if (!ensureConnected()) {
            return false;
        }
        AccessibilityNodeInfo root = getRootForDisplay(targetDisplayId);
        if (root == null) {
            return false;
        }
        try {
            AccessibilityNodeInfo focused = root.findFocus(AccessibilityNodeInfo.FOCUS_INPUT);
            if (focused == null) {
                return false;
            }
            try {
                Bundle args = new Bundle();
                args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text);
                return focused.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
            } finally {
                safeRecycle(focused);
            }
        } finally {
            safeRecycle(root);
        }
    }

    private static void safeRecycle(AccessibilityNodeInfo node) {
        if (Build.VERSION.SDK_INT < 34) {
            try {
                node.recycle();
            } catch (Throwable t) {
                // ignore
            }
        }
    }

    private static String shortClassName(String cls) {
        int idx = cls.lastIndexOf('.');
        return idx >= 0 && idx + 1 < cls.length() ? cls.substring(idx + 1) : cls;
    }

    private static String shortRid(String rid) {
        int idx = rid.indexOf(":id/");
        return idx >= 0 && idx + 4 < rid.length() ? rid.substring(idx + 4) : rid;
    }

    private static String truncate(String s, int max) {
        return s.length() > max ? s.substring(0, max) : s;
    }

    private static String quoteJson(String s) {
        StringBuilder sb = new StringBuilder(s.length() + 2);
        appendJsonString(sb, s);
        return sb.toString();
    }

    private static void appendJsonString(StringBuilder out, String s) {
        out.append('"');
        int len = s.length();
        for (int i = 0; i < len; ++i) {
            char c = s.charAt(i);
            switch (c) {
                case '"':
                    out.append("\\\"");
                    break;
                case '\\':
                    out.append("\\\\");
                    break;
                case '\n':
                    out.append("\\n");
                    break;
                case '\r':
                    out.append("\\r");
                    break;
                case '\t':
                    out.append("\\t");
                    break;
                default:
                    if (c < 0x20) {
                        out.append(String.format("\\u%04x", (int) c));
                    } else {
                        out.append(c);
                    }
                    break;
            }
        }
        out.append('"');
    }
}
