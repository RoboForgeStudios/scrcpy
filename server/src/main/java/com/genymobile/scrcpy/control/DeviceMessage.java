package com.genymobile.scrcpy.control;

public final class DeviceMessage {

    public static final int TYPE_CLIPBOARD = 0;
    public static final int TYPE_ACK_CLIPBOARD = 1;
    public static final int TYPE_UHID_OUTPUT = 2;
    public static final int TYPE_ACTION_ACK = 3;
    public static final int TYPE_FOREGROUND_CHANGED = 4;
    public static final int TYPE_UI_TREE = 5;

    private int type;
    private String text;
    private String text2;
    private long sequence;
    private long timestampNs;
    private int id;
    private int flags;
    private byte[] data;

    private DeviceMessage() {
    }

    public static DeviceMessage createClipboard(String text) {
        DeviceMessage event = new DeviceMessage();
        event.type = TYPE_CLIPBOARD;
        event.text = text;
        return event;
    }

    public static DeviceMessage createAckClipboard(long sequence) {
        DeviceMessage event = new DeviceMessage();
        event.type = TYPE_ACK_CLIPBOARD;
        event.sequence = sequence;
        return event;
    }

    public static DeviceMessage createUhidOutput(int id, byte[] data) {
        DeviceMessage event = new DeviceMessage();
        event.type = TYPE_UHID_OUTPUT;
        event.id = id;
        event.data = data;
        return event;
    }

    public static DeviceMessage createActionAck(long sequence, boolean ok, long timestampNs) {
        DeviceMessage event = new DeviceMessage();
        event.type = TYPE_ACTION_ACK;
        event.sequence = sequence;
        event.flags = ok ? 1 : 0;
        event.timestampNs = timestampNs;
        return event;
    }

    public static DeviceMessage createForegroundChanged(String pkg, String activity) {
        DeviceMessage event = new DeviceMessage();
        event.type = TYPE_FOREGROUND_CHANGED;
        event.text = pkg != null ? pkg : "";
        event.text2 = activity != null ? activity : "";
        return event;
    }

    public static DeviceMessage createUiTree(long requestId, int flags, int elapsedMs, byte[] jsonUtf8) {
        DeviceMessage event = new DeviceMessage();
        event.type = TYPE_UI_TREE;
        event.sequence = requestId;
        event.flags = flags;
        event.id = elapsedMs;
        event.data = jsonUtf8;
        return event;
    }

    public int getType() {
        return type;
    }

    public String getText() {
        return text;
    }

    public long getSequence() {
        return sequence;
    }

    public int getId() {
        return id;
    }

    public byte[] getData() {
        return data;
    }

    public String getText2() {
        return text2;
    }

    public long getTimestampNs() {
        return timestampNs;
    }

    public int getFlags() {
        return flags;
    }
}
