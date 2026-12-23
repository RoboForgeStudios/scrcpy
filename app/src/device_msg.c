#include "device_msg.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "util/binary.h"
#include "util/log.h"

ssize_t
sc_device_msg_deserialize(const uint8_t *buf, size_t len,
                          struct sc_device_msg *msg) {
    if (!len) {
        return 0; // no message
    }

    msg->type = buf[0];
    switch (msg->type) {
        case DEVICE_MSG_TYPE_CLIPBOARD: {
            if (len < 5) {
                // at least type + empty string length
                return 0; // no complete message
            }
            size_t clipboard_len = sc_read32be(&buf[1]);
            if (clipboard_len > len - 5) {
                return 0; // no complete message
            }
            char *text = malloc(clipboard_len + 1);
            if (!text) {
                LOG_OOM();
                return -1;
            }
            if (clipboard_len) {
                memcpy(text, &buf[5], clipboard_len);
            }
            text[clipboard_len] = '\0';

            msg->clipboard.text = text;
            return 5 + clipboard_len;
        }
        case DEVICE_MSG_TYPE_ACK_CLIPBOARD: {
            if (len < 9) {
                return 0; // no complete message
            }
            uint64_t sequence = sc_read64be(&buf[1]);
            msg->ack_clipboard.sequence = sequence;
            return 9;
        }
        case DEVICE_MSG_TYPE_UHID_OUTPUT: {
            if (len < 5) {
                // at least id + size
                return 0; // not available
            }
            uint16_t id = sc_read16be(&buf[1]);
            size_t size = sc_read16be(&buf[3]);
            if (size > len - 5) {
                return 0; // not available
            }
            uint8_t *data = malloc(size);
            if (!data) {
                LOG_OOM();
                return -1;
            }
            if (size) {
                memcpy(data, &buf[5], size);
            }

            msg->uhid_output.id = id;
            msg->uhid_output.size = size;
            msg->uhid_output.data = data;

            return 5 + size;
        }
        case DEVICE_MSG_TYPE_ACTION_ACK: {
            if (len < 18) {
                return 0;
            }
            msg->action_ack.sequence = sc_read64be(&buf[1]);
            msg->action_ack.ok = buf[9];
            msg->action_ack.timestamp_ns = sc_read64be(&buf[10]);
            return 18;
        }
        case DEVICE_MSG_TYPE_FOREGROUND_CHANGED: {
            if (len < 3) {
                return 0;
            }
            size_t pkg_len = buf[1];
            if (len < 2 + pkg_len + 1) {
                return 0;
            }
            size_t act_len = buf[2 + pkg_len];
            size_t total = 3 + pkg_len + act_len;
            if (len < total) {
                return 0;
            }
            char *pkg = malloc(pkg_len + 1);
            char *act = malloc(act_len + 1);
            if (!pkg || !act) {
                free(pkg);
                free(act);
                LOG_OOM();
                return -1;
            }
            if (pkg_len) {
                memcpy(pkg, &buf[2], pkg_len);
            }
            pkg[pkg_len] = '\0';
            if (act_len) {
                memcpy(act, &buf[3 + pkg_len], act_len);
            }
            act[act_len] = '\0';
            msg->foreground_changed.package = pkg;
            msg->foreground_changed.activity = act;
            return (ssize_t) total;
        }
        case DEVICE_MSG_TYPE_UI_TREE: {
            if (len < 18) {
                return 0;
            }
            uint64_t req_id = sc_read64be(&buf[1]);
            uint8_t flags = buf[9];
            uint32_t elapsed_ms = sc_read32be(&buf[10]);
            size_t json_len = sc_read32be(&buf[14]);
            if (json_len > DEVICE_MSG_MAX_SIZE) {
                LOGE("UI tree message too large: %u", (unsigned) json_len);
                return -1;
            }
            if (len < 18 + json_len) {
                return 0;
            }
            char *json = malloc(json_len + 1);
            if (!json) {
                LOG_OOM();
                return -1;
            }
            if (json_len) {
                memcpy(json, &buf[18], json_len);
            }
            json[json_len] = '\0';
            msg->ui_tree.request_id = req_id;
            msg->ui_tree.flags = flags;
            msg->ui_tree.elapsed_ms = elapsed_ms;
            msg->ui_tree.json_len = (uint32_t) json_len;
            msg->ui_tree.json = json;
            return (ssize_t) (18 + json_len);
        }
        default:
            LOGW("Unknown device message type: %d", (int) msg->type);
            return -1; // error, we cannot recover
    }
}

void
sc_device_msg_destroy(struct sc_device_msg *msg) {
    switch (msg->type) {
        case DEVICE_MSG_TYPE_CLIPBOARD:
            free(msg->clipboard.text);
            break;
        case DEVICE_MSG_TYPE_UHID_OUTPUT:
            free(msg->uhid_output.data);
            break;
        case DEVICE_MSG_TYPE_FOREGROUND_CHANGED:
            free(msg->foreground_changed.package);
            free(msg->foreground_changed.activity);
            break;
        case DEVICE_MSG_TYPE_UI_TREE:
            free(msg->ui_tree.json);
            break;
        default:
            // nothing to do
            break;
    }
}
