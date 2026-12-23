#include "agent/agent_api.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_timer.h>

#include "android/input.h"
#include "android/keycodes.h"
#include "control_msg.h"
#include "util/log.h"
#include "util/rand.h"

#define SC_AGENT_PROTOCOL_VERSION 1
#define SC_AGENT_MAX_LINE_LEN (256 * 1024)
#define SC_AGENT_SWIPE_STEP_MS 16

static bool
parse_bind_spec(const char *spec, uint32_t *out_addr, uint16_t *out_port) {
    if (!spec || !*spec) {
        return false;
    }

    const char *colon = strrchr(spec, ':');
    if (!colon) {
        // Port only -> default to 127.0.0.1
        char *end = NULL;
        unsigned long p = strtoul(spec, &end, 10);
        if (!end || *end != '\0' || p == 0 || p > 65535) {
            return false;
        }
        *out_addr = IPV4_LOCALHOST;
        *out_port = (uint16_t) p;
        return true;
    }

    size_t host_len = (size_t) (colon - spec);
    if (host_len == 0 || host_len >= 64) {
        return false;
    }
    char host[64];
    memcpy(host, spec, host_len);
    host[host_len] = '\0';

    if (strcmp(host, "localhost") == 0) {
        *out_addr = IPV4_LOCALHOST;
    } else if (!net_parse_ipv4(host, out_addr)) {
        return false;
    }

    char *end = NULL;
    unsigned long p = strtoul(colon + 1, &end, 10);
    if (!end || *end != '\0' || p == 0 || p > 65535) {
        return false;
    }
    *out_port = (uint16_t) p;
    return true;
}

static void
generate_token(char out[65]) {
    struct sc_rand r;
    sc_rand_init(&r);
    uint64_t a = sc_rand_u64(&r);
    uint64_t b = sc_rand_u64(&r);
    snprintf(out, 65, "%016" PRIx64 "%016" PRIx64, a, b);
}

// --- Minimal JSON helpers (no external dependency) ---

static const char *
json_find_value(const char *json, const char *key) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = json;
    size_t pat_len = strlen(pat);

    while ((p = strstr(p, pat)) != NULL) {
        const char *after = p + pat_len;
        while (*after && isspace((unsigned char) *after)) {
            ++after;
        }
        if (*after == ':') {
            ++after;
            while (*after && isspace((unsigned char) *after)) {
                ++after;
            }
            return after;
        }
        p += pat_len;
    }
    return NULL;
}

static bool
json_get_string(const char *json, const char *key, char *out, size_t out_size) {
    const char *v = json_find_value(json, key);
    if (!v || *v != '"') {
        return false;
    }
    ++v;
    size_t i = 0;
    while (*v && *v != '"' && i + 1 < out_size) {
        if (*v == '\\' && v[1]) {
            ++v;
            switch (*v) {
                case 'n': out[i++] = '\n'; break;
                case 'r': out[i++] = '\r'; break;
                case 't': out[i++] = '\t'; break;
                case '\\': out[i++] = '\\'; break;
                case '"': out[i++] = '"'; break;
                case '/': out[i++] = '/'; break;
                default: out[i++] = *v; break;
            }
            ++v;
        } else {
            out[i++] = *v++;
        }
    }
    out[i] = '\0';
    return true;
}

static bool
json_get_i64(const char *json, const char *key, int64_t *out) {
    const char *v = json_find_value(json, key);
    if (!v || (!isdigit((unsigned char) *v) && *v != '-')) {
        return false;
    }
    char *end = NULL;
    *out = strtoll(v, &end, 10);
    return end != v;
}

static bool
json_get_f64(const char *json, const char *key, double *out) {
    const char *v = json_find_value(json, key);
    if (!v || (!isdigit((unsigned char) *v) && *v != '-' && *v != '.')) {
        return false;
    }
    char *end = NULL;
    *out = strtod(v, &end);
    return end != v;
}

static bool
json_get_bool(const char *json, const char *key, bool *out) {
    const char *v = json_find_value(json, key);
    if (!v) {
        return false;
    }
    if (strncmp(v, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(v, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool
send_json_and_binary(struct sc_agent_api *api,
                     sc_socket sock,
                     const uint8_t *bin,
                     size_t bin_len,
                     const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return false;
    }
    size_t len = (size_t) n;
    if (len > sizeof(buf) - 2) {
        len = sizeof(buf) - 2;
    }
    buf[len++] = '\n';

    sc_mutex_lock(&api->send_mutex);
    bool ok = (net_send_all(sock, buf, len) == (ssize_t) len);
    if (ok && bin && bin_len > 0) {
        ok = (net_send_all(sock, bin, bin_len) == (ssize_t) bin_len);
    }
    sc_mutex_unlock(&api->send_mutex);
    return ok;
}

static void
on_frame_changed(const struct sc_agent_frame_meta *meta, void *userdata) {
    struct sc_agent_api *api = userdata;
    if (meta->changed_ratio < 0.005f) {
        return;
    }

    sc_mutex_lock(&api->state_mutex);
    sc_socket sock = api->client_authed ? api->client_socket : SC_SOCKET_NONE;
    sc_mutex_unlock(&api->state_mutex);

    if (sock == SC_SOCKET_NONE) {
        return;
    }

    send_json_and_binary(
        api, sock, NULL, 0,
        "{\"event\":\"screen.changed\",\"frame_id\":%" PRIu64
        ",\"ts_ms\":%" PRIi64
        ",\"changed_ratio\":%.4f,\"roi\":[%u,%u,%u,%u]}",
        meta->frame_id, meta->ts_ms, meta->changed_ratio,
        meta->roi.x, meta->roi.y, meta->roi.w, meta->roi.h
    );
}

static bool
wait_action_ack(struct sc_agent_api *api,
                uint32_t timeout_ms,
                uint64_t *out_seq,
                bool *out_ok,
                uint64_t *out_ts_ns) {
    if (!api->controller) {
        return false;
    }

    sc_mutex_lock(&api->state_mutex);
    uint64_t seq = ++api->next_seq;
    sc_mutex_unlock(&api->state_mutex);

    struct sc_control_msg ping;
    ping.type = SC_CONTROL_MSG_TYPE_AGENT_ACTION_PING;
    ping.agent_action_ping.sequence = seq;
    if (!sc_controller_push_msg(api->controller, &ping)) {
        return false;
    }

    sc_tick deadline = sc_tick_now() + SC_TICK_FROM_MS(timeout_ms);
    bool got = false;
    sc_mutex_lock(&api->state_mutex);
    while (!api->stopped) {
        if (api->last_ack_seq >= seq) {
            if (out_seq) *out_seq = api->last_ack_seq;
            if (out_ok) *out_ok = api->last_ack_ok;
            if (out_ts_ns) *out_ts_ns = api->last_ack_ts_ns;
            got = true;
            break;
        }
        if (!sc_cond_timedwait(&api->reply_cond, &api->state_mutex, deadline)) {
            break;
        }
    }
    sc_mutex_unlock(&api->state_mutex);
    return got;
}

void
sc_agent_api_on_device_msg(const struct sc_device_msg *msg, void *userdata) {
    struct sc_agent_api *api = userdata;

    switch (msg->type) {
        case DEVICE_MSG_TYPE_ACTION_ACK:
            sc_mutex_lock(&api->state_mutex);
            api->last_ack_seq = msg->action_ack.sequence;
            api->last_ack_ok = msg->action_ack.ok != 0;
            api->last_ack_ts_ns = msg->action_ack.timestamp_ns;
            sc_cond_broadcast(&api->reply_cond);
            sc_mutex_unlock(&api->state_mutex);
            break;
        case DEVICE_MSG_TYPE_FOREGROUND_CHANGED: {
            char pkg[256];
            char act[256];
            sc_mutex_lock(&api->state_mutex);
            snprintf(api->fg_package, sizeof(api->fg_package), "%s",
                     msg->foreground_changed.package ? msg->foreground_changed.package : "");
            snprintf(api->fg_activity, sizeof(api->fg_activity), "%s",
                     msg->foreground_changed.activity ? msg->foreground_changed.activity : "");
            memcpy(pkg, api->fg_package, sizeof(pkg));
            memcpy(act, api->fg_activity, sizeof(act));
            sc_socket sock = api->client_authed ? api->client_socket : SC_SOCKET_NONE;
            sc_mutex_unlock(&api->state_mutex);

            if (sock != SC_SOCKET_NONE) {
                send_json_and_binary(
                    api, sock, NULL, 0,
                    "{\"event\":\"activity.changed\",\"package\":\"%s\",\"activity\":\"%s\"}",
                    pkg, act
                );
            }
            break;
        }
        case DEVICE_MSG_TYPE_UI_TREE: {
            char *copy = NULL;
            if (msg->ui_tree.json_len > 0 && msg->ui_tree.json) {
                copy = malloc(msg->ui_tree.json_len + 1);
                if (copy) {
                    memcpy(copy, msg->ui_tree.json, msg->ui_tree.json_len);
                    copy[msg->ui_tree.json_len] = '\0';
                }
            }
            sc_mutex_lock(&api->state_mutex);
            free(api->last_ui_json);
            api->last_ui_json = copy;
            api->last_ui_json_len = copy ? msg->ui_tree.json_len : 0;
            api->last_ui_req_id = msg->ui_tree.request_id;
            api->last_ui_flags = msg->ui_tree.flags;
            api->last_ui_elapsed_ms = msg->ui_tree.elapsed_ms;
            sc_cond_broadcast(&api->reply_cond);
            sc_mutex_unlock(&api->state_mutex);
            break;
        }
        default:
            break;
    }
}

static bool
push_touch(struct sc_controller *ctrl,
           enum android_motionevent_action action,
           int32_t x, int32_t y,
           uint32_t w, uint32_t h,
           float pressure) {
    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
    msg.inject_touch_event.action = action;
    msg.inject_touch_event.action_button = 0;
    msg.inject_touch_event.buttons = 0;
    msg.inject_touch_event.pointer_id = SC_POINTER_ID_GENERIC_FINGER;
    msg.inject_touch_event.position.point.x = x;
    msg.inject_touch_event.position.point.y = y;
    msg.inject_touch_event.position.screen_size.width = (uint16_t) w;
    msg.inject_touch_event.position.screen_size.height = (uint16_t) h;
    msg.inject_touch_event.pressure = pressure;
    return sc_controller_push_msg(ctrl, &msg);
}

static bool
push_key(struct sc_controller *ctrl,
         enum android_keyevent_action action,
         enum android_keycode keycode,
         enum android_metastate meta) {
    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_KEYCODE;
    msg.inject_keycode.action = action;
    msg.inject_keycode.keycode = keycode;
    msg.inject_keycode.repeat = 0;
    msg.inject_keycode.metastate = meta;
    return sc_controller_push_msg(ctrl, &msg);
}

static bool
push_clipboard(struct sc_controller *ctrl, const char *text, bool paste) {
    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_SET_CLIPBOARD;
    msg.set_clipboard.sequence = 0;
    msg.set_clipboard.paste = paste;
    msg.set_clipboard.text = strdup(text);
    if (!msg.set_clipboard.text) {
        LOG_OOM();
        return false;
    }
    return sc_controller_push_msg(ctrl, &msg);
}

void
sc_agent_api_human_takeover(void *userdata) {
    struct sc_agent_api *api = userdata;
    if (!api) {
        return;
    }
    bool changed = false;
    sc_socket sock = SC_SOCKET_NONE;
    sc_mutex_lock(&api->state_mutex);
    if (!api->paused_by_human) {
        api->paused_by_human = true;
        changed = true;
    }
    if (api->client_authed) {
        sock = api->client_socket;
    }
    sc_mutex_unlock(&api->state_mutex);

    if (changed) {
        sc_agent_hud_set_paused(&api->hud, true);
        LOGI("Agent API paused by human takeover");
        if (sock != SC_SOCKET_NONE) {
            send_json_and_binary(
                api, sock, NULL, 0,
                "{\"event\":\"agent.paused\",\"reason\":\"human_takeover\"}"
            );
        }
    }
}

static bool
check_action_guard(struct sc_agent_api *api, sc_socket sock, int64_t id) {
    sc_mutex_lock(&api->state_mutex);
    bool paused = api->paused_by_human;
    bool rate_ok = !paused && sc_agent_policy_check_rate_limit(&api->policy);
    sc_mutex_unlock(&api->state_mutex);

    if (paused) {
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"PAUSED_BY_HUMAN\"}",
            id
        );
        return false;
    }
    if (!rate_ok) {
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"RATE_LIMITED\"}",
            id
        );
        return false;
    }
    return true;
}

static bool
check_not_stale(struct sc_agent_api *api, sc_socket sock, int64_t id,
                const char *json, struct sc_agent_frame_meta *meta) {
    int64_t expected_id = 0;
    if (!json_get_i64(json, "expect_frame_id", &expected_id)) {
        return true;
    }
    if ((uint64_t) expected_id != meta->frame_id) {
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"STALE_SCREEN\","
            "\"expected_frame_id\":%" PRIi64 ",\"current_frame_id\":%" PRIu64 "}",
            id, expected_id, meta->frame_id
        );
        return false;
    }
    return true;
}

static void
handle_command(struct sc_agent_api *api, sc_socket sock, const char *line) {
    int64_t id = 0;
    json_get_i64(line, "id", &id);

    char cmd[64] = {0};
    if (!json_get_string(line, "cmd", cmd, sizeof(cmd))) {
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"MISSING_CMD\"}",
                             id);
        return;
    }

    if (strcmp(cmd, "auth") == 0) {
        char token[128] = {0};
        if (!json_get_string(line, "token", token, sizeof(token))
                || strcmp(token, api->token) != 0) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"UNAUTHORIZED\"}",
                                 id);
            return;
        }
        sc_mutex_lock(&api->state_mutex);
        api->client_authed = true;
        sc_mutex_unlock(&api->state_mutex);

        struct sc_agent_frame_meta meta = {0};
        sc_agent_frame_store_get_meta(&api->frame_store, &meta);
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"protocol\":%d,"
            "\"width\":%u,\"height\":%u,\"frame_id\":%" PRIu64 ",\"serial\":\"%s\"}",
            id, SC_AGENT_PROTOCOL_VERSION, meta.width, meta.height,
            meta.frame_id, api->serial
        );
        return;
    }

    sc_mutex_lock(&api->state_mutex);
    bool authed = api->client_authed;
    sc_mutex_unlock(&api->state_mutex);
    if (!authed) {
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"AUTH_REQUIRED\"}",
                             id);
        return;
    }

    if (strcmp(cmd, "device.info") == 0) {
        struct sc_agent_frame_meta meta = {0};
        bool has_frame = sc_agent_frame_store_get_meta(&api->frame_store, &meta);
        char pkg[256];
        char act[256];
        sc_mutex_lock(&api->state_mutex);
        memcpy(pkg, api->fg_package, sizeof(pkg));
        memcpy(act, api->fg_activity, sizeof(act));
        sc_mutex_unlock(&api->state_mutex);
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"has_frame\":%s,"
            "\"width\":%u,\"height\":%u,\"frame_id\":%" PRIu64
            ",\"serial\":\"%s\",\"package\":\"%s\",\"activity\":\"%s\"}",
            id, has_frame ? "true" : "false", meta.width, meta.height,
            meta.frame_id, api->serial, pkg, act
        );
        return;
    }

    if (strcmp(cmd, "ui.dump") == 0) {
        if (!api->controller) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_CONTROLLER\"}",
                                 id);
            return;
        }
        int64_t max_nodes = 250;
        int64_t max_depth = 20;
        int64_t timeout_ms = 3000;
        bool include_invisible = false;
        json_get_i64(line, "max_nodes", &max_nodes);
        json_get_i64(line, "max_depth", &max_depth);
        json_get_i64(line, "timeout_ms", &timeout_ms);
        json_get_bool(line, "include_invisible", &include_invisible);

        sc_mutex_lock(&api->state_mutex);
        uint64_t req_id = ++api->next_seq;
        sc_mutex_unlock(&api->state_mutex);

        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_AGENT_GET_UI_TREE;
        msg.agent_get_ui_tree.request_id = req_id;
        msg.agent_get_ui_tree.max_nodes = (uint32_t) max_nodes;
        msg.agent_get_ui_tree.max_depth = (uint32_t) max_depth;
        msg.agent_get_ui_tree.flags = include_invisible ? 1 : 0;

        sc_tick t0 = sc_tick_now();
        if (!sc_controller_push_msg(api->controller, &msg)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"SEND_FAILED\"}",
                                 id);
            return;
        }

        sc_tick deadline = t0 + SC_TICK_FROM_MS(timeout_ms);
        bool got = false;
        uint8_t flags = 0;
        uint32_t elapsed_dev = 0;
        char *json_copy = NULL;
        uint32_t json_len = 0;

        sc_mutex_lock(&api->state_mutex);
        while (!api->stopped) {
            if (api->last_ui_req_id == req_id) {
                flags = api->last_ui_flags;
                elapsed_dev = api->last_ui_elapsed_ms;
                json_len = api->last_ui_json_len;
                json_copy = api->last_ui_json;
                api->last_ui_json = NULL;
                api->last_ui_json_len = 0;
                got = true;
                break;
            }
            if (!sc_cond_timedwait(&api->reply_cond, &api->state_mutex, deadline)) {
                break;
            }
        }
        sc_mutex_unlock(&api->state_mutex);

        if (!got) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"TIMEOUT\"}",
                                 id);
            return;
        }

        struct sc_agent_frame_meta meta = {0};
        sc_agent_frame_store_get_meta(&api->frame_store, &meta);
        double total_ms = (double) (sc_tick_now() - t0) / 1000.0;

        send_json_and_binary(
            api, sock, (const uint8_t *) json_copy, json_len,
            "{\"id\":%" PRIi64 ",\"ok\":%s,\"frame_id\":%" PRIu64
            ",\"sparse_tree\":%s,\"truncated\":%s"
            ",\"elapsed_device_ms\":%u,\"elapsed_total_ms\":%.2f"
            ",\"binary_len\":%u}",
            id, (flags & 1) ? "true" : "false", meta.frame_id,
            (flags & 2) ? "true" : "false",
            (flags & 4) ? "true" : "false",
            elapsed_dev, total_ms, json_len
        );
        free(json_copy);
        return;
    }

    if (strcmp(cmd, "action.sync") == 0) {
        int64_t timeout_ms = 2000;
        json_get_i64(line, "timeout_ms", &timeout_ms);
        uint64_t seq = 0, ts_ns = 0;
        bool ack_ok = false;
        sc_tick t0 = sc_tick_now();
        bool got = wait_action_ack(api, (uint32_t) timeout_ms, &seq, &ack_ok, &ts_ns);
        double rtt_ms = (double) (sc_tick_now() - t0) / 1000.0;
        if (!got) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"TIMEOUT\"}",
                                 id);
            return;
        }
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":%s,\"seq\":%" PRIu64
            ",\"device_ts_ns\":%" PRIu64 ",\"rtt_ms\":%.2f}",
            id, ack_ok ? "true" : "false", seq, ts_ns, rtt_ms
        );
        return;
    }

    if (strcmp(cmd, "input.replace_text") == 0) {
        if (!api->controller) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_CONTROLLER\"}",
                                 id);
            return;
        }
        char text[8192] = {0};
        if (!json_get_string(line, "text", text, sizeof(text))) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"MISSING_TEXT\"}",
                                 id);
            return;
        }
        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_AGENT_REPLACE_TEXT;
        msg.agent_replace_text.text = strdup(text);
        bool ok = (msg.agent_replace_text.text != NULL)
                && sc_controller_push_msg(api->controller, &msg);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    if (strcmp(cmd, "frame.grab") == 0) {
        char fmt_str[32] = "mjpeg";
        json_get_string(line, "format", fmt_str, sizeof(fmt_str));
        enum sc_agent_frame_format fmt = SC_AGENT_FRAME_FORMAT_MJPEG;
        if (strcmp(fmt_str, "raw_nv12") == 0) {
            fmt = SC_AGENT_FRAME_FORMAT_RAW_NV12;
        } else if (strcmp(fmt_str, "raw_y") == 0) {
            fmt = SC_AGENT_FRAME_FORMAT_RAW_Y;
        }

        int64_t quality = 80;
        json_get_i64(line, "quality", &quality);

        struct sc_agent_frame_meta meta = {0};
        uint8_t *buf = NULL;
        size_t len = 0;
        if (!sc_agent_frame_store_grab(&api->frame_store, fmt, (int) quality,
                                       &meta, &buf, &len)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_FRAME\"}",
                                 id);
            return;
        }

        send_json_and_binary(
            api, sock, buf, len,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"format\":\"%s\","
            "\"frame_id\":%" PRIu64 ",\"ts_ms\":%" PRIi64
            ",\"width\":%u,\"height\":%u,\"changed_ratio\":%.4f,"
            "\"roi\":[%u,%u,%u,%u],\"binary_len\":%zu}",
            id, fmt_str, meta.frame_id, meta.ts_ms,
            meta.width, meta.height, meta.changed_ratio,
            meta.roi.x, meta.roi.y, meta.roi.w, meta.roi.h, len
        );
        free(buf);
        return;
    }

    if (strcmp(cmd, "frame.wait_change") == 0) {
        int64_t since = 0;
        int64_t timeout_ms = 2000;
        double min_diff = 0.005;
        json_get_i64(line, "since_frame_id", &since);
        json_get_i64(line, "timeout_ms", &timeout_ms);
        json_get_f64(line, "min_diff", &min_diff);

        struct sc_agent_frame_meta meta = {0};
        bool changed = sc_agent_frame_store_wait_change(
            &api->frame_store, (uint64_t) since, (uint32_t) timeout_ms,
            (float) min_diff, &meta
        );
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"changed\":%s,"
            "\"frame_id\":%" PRIu64 ",\"changed_ratio\":%.4f,\"roi\":[%u,%u,%u,%u]}",
            id, changed ? "true" : "false", meta.frame_id, meta.changed_ratio,
            meta.roi.x, meta.roi.y, meta.roi.w, meta.roi.h
        );
        return;
    }

    if (strcmp(cmd, "frame.wait_stable") == 0) {
        int64_t quiet_ms = 150;
        int64_t timeout_ms = 3000;
        double max_diff = 0.01;
        json_get_i64(line, "quiet_ms", &quiet_ms);
        json_get_i64(line, "timeout_ms", &timeout_ms);
        json_get_f64(line, "max_diff", &max_diff);

        struct sc_agent_frame_meta meta = {0};
        bool stable = sc_agent_frame_store_wait_stable(
            &api->frame_store, (uint32_t) quiet_ms, (uint32_t) timeout_ms,
            (float) max_diff, &meta
        );
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"stable\":%s,"
            "\"frame_id\":%" PRIu64 ",\"changed_ratio\":%.4f}",
            id, stable ? "true" : "false", meta.frame_id, meta.changed_ratio
        );
        return;
    }

    if (!api->controller) {
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_CONTROLLER\"}",
                             id);
        return;
    }

    if (strcmp(cmd, "guard.status") == 0) {
        sc_mutex_lock(&api->state_mutex);
        bool paused = api->paused_by_human;
        uint32_t rpm = api->policy.max_actions_per_minute;
        uint32_t allow_n = (uint32_t) api->policy.allow_count;
        uint32_t deny_n = (uint32_t) api->policy.deny_count;
        uint32_t confirm_n = (uint32_t) api->policy.confirm_count;
        sc_mutex_unlock(&api->state_mutex);
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"paused\":%s,"
            "\"max_actions_per_minute\":%u,\"allow_count\":%u,"
            "\"deny_count\":%u,\"confirm_count\":%u}",
            id, paused ? "true" : "false", rpm, allow_n, deny_n, confirm_n
        );
        return;
    }

    if (strcmp(cmd, "agent.pause") == 0) {
        sc_mutex_lock(&api->state_mutex);
        api->paused_by_human = true;
        sc_mutex_unlock(&api->state_mutex);
        sc_agent_hud_set_paused(&api->hud, true);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":true,\"paused\":true}", id);
        return;
    }

    if (strcmp(cmd, "agent.resume") == 0) {
        sc_mutex_lock(&api->state_mutex);
        api->paused_by_human = false;
        sc_mutex_unlock(&api->state_mutex);
        sc_agent_hud_set_paused(&api->hud, false);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":true,\"paused\":false}", id);
        return;
    }

    if (strcmp(cmd, "guard.confirm_proof") == 0) {
        // Returns raw MJPEG proof of current screen so confirmation UIs never
        // rely on an LLM-generated summary.
        struct sc_agent_frame_meta meta = {0};
        uint8_t *buf = NULL;
        size_t len = 0;
        if (!sc_agent_frame_store_grab(&api->frame_store,
                                       SC_AGENT_FRAME_FORMAT_MJPEG, 80,
                                       &meta, &buf, &len)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_FRAME\"}",
                                 id);
            return;
        }
        char pkg[256];
        sc_mutex_lock(&api->state_mutex);
        memcpy(pkg, api->fg_package, sizeof(pkg));
        sc_mutex_unlock(&api->state_mutex);
        send_json_and_binary(
            api, sock, buf, len,
            "{\"id\":%" PRIi64 ",\"ok\":true,\"proof_format\":\"mjpeg\","
            "\"frame_id\":%" PRIu64 ",\"package\":\"%s\",\"binary_len\":%zu}",
            id, meta.frame_id, pkg, len
        );
        free(buf);
        return;
    }

    if (strcmp(cmd, "video.clip_save") == 0) {
        char path[1024] = {0};
        if (!json_get_string(line, "path", path, sizeof(path))) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"MISSING_PATH\"}",
                                 id);
            return;
        }
        int64_t last_seconds = SC_AGENT_CLIP_DEFAULT_SEC;
        json_get_i64(line, "last_seconds", &last_seconds);
        size_t bytes = 0;
        uint32_t pkts = 0;
        sc_tick t0 = sc_tick_now();
        bool ok = sc_agent_clip_buffer_save(&api->clip_buffer, path,
                                            (uint32_t) last_seconds,
                                            &bytes, &pkts);
        double save_ms = (double) (sc_tick_now() - t0) / 1000.0;
        send_json_and_binary(
            api, sock, NULL, 0,
            "{\"id\":%" PRIi64 ",\"ok\":%s,\"bytes\":%zu,\"packets\":%u,\"save_ms\":%.2f}",
            id, ok ? "true" : "false", bytes, pkts, save_ms
        );
        return;
    }

    if (strcmp(cmd, "input.tap") == 0) {
        if (!check_action_guard(api, sock, id)) {
            return;
        }
        struct sc_agent_frame_meta meta = {0};
        if (!sc_agent_frame_store_get_meta(&api->frame_store, &meta)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_FRAME\"}",
                                 id);
            return;
        }
        if (!check_not_stale(api, sock, id, line, &meta)) {
            return;
        }

        int64_t x = 0, y = 0, duration_ms = 40, times = 1, delay_ms = 60;
        json_get_i64(line, "x", &x);
        json_get_i64(line, "y", &y);
        json_get_i64(line, "duration_ms", &duration_ms);
        json_get_i64(line, "times", &times);
        json_get_i64(line, "delay_ms", &delay_ms);
        if (times < 1) times = 1;
        if (times > 10) times = 10;

        sc_agent_hud_record_tap(&api->hud, (int32_t) x, (int32_t) y,
                                meta.width, meta.height);

        bool ok = true;
        for (int64_t i = 0; i < times && ok; ++i) {
            if (i > 0 && delay_ms > 0) {
                SDL_Delay((Uint32) delay_ms);
            }
            ok = push_touch(api->controller, AMOTION_EVENT_ACTION_DOWN,
                            (int32_t) x, (int32_t) y, meta.width, meta.height, 1.0f);
            if (duration_ms > 0) {
                SDL_Delay((Uint32) duration_ms);
            }
            ok &= push_touch(api->controller, AMOTION_EVENT_ACTION_UP,
                             (int32_t) x, (int32_t) y, meta.width, meta.height, 0.0f);
        }

        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s,\"frame_id\":%" PRIu64 "}",
                             id, ok ? "true" : "false", meta.frame_id);
        return;
    }

    if (strcmp(cmd, "input.swipe") == 0) {
        if (!check_action_guard(api, sock, id)) {
            return;
        }
        struct sc_agent_frame_meta meta = {0};
        if (!sc_agent_frame_store_get_meta(&api->frame_store, &meta)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"NO_FRAME\"}",
                                 id);
            return;
        }
        if (!check_not_stale(api, sock, id, line, &meta)) {
            return;
        }

        int64_t x1 = 0, y1 = 0, x2 = 0, y2 = 0, duration_ms = 300;
        json_get_i64(line, "x1", &x1);
        json_get_i64(line, "y1", &y1);
        json_get_i64(line, "x2", &x2);
        json_get_i64(line, "y2", &y2);
        json_get_i64(line, "duration_ms", &duration_ms);
        if (duration_ms < 50) duration_ms = 50;

        sc_agent_hud_record_swipe(&api->hud, (int32_t) x1, (int32_t) y1,
                                  (int32_t) x2, (int32_t) y2,
                                  meta.width, meta.height);

        int steps = (int) (duration_ms / SC_AGENT_SWIPE_STEP_MS);
        if (steps < 2) steps = 2;
        if (steps > 120) steps = 120;

        bool ok = push_touch(api->controller, AMOTION_EVENT_ACTION_DOWN,
                             (int32_t) x1, (int32_t) y1,
                             meta.width, meta.height, 1.0f);
        Uint32 step_delay = (Uint32) (duration_ms / steps);
        for (int s = 1; s <= steps && ok; ++s) {
            if (step_delay > 0) {
                SDL_Delay(step_delay);
            }
            int32_t cx = (int32_t) (x1 + ((x2 - x1) * s) / steps);
            int32_t cy = (int32_t) (y1 + ((y2 - y1) * s) / steps);
            ok = push_touch(api->controller, AMOTION_EVENT_ACTION_MOVE,
                            cx, cy, meta.width, meta.height, 1.0f);
        }
        ok &= push_touch(api->controller, AMOTION_EVENT_ACTION_UP,
                         (int32_t) x2, (int32_t) y2,
                         meta.width, meta.height, 0.0f);

        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s,\"frame_id\":%" PRIu64 "}",
                             id, ok ? "true" : "false", meta.frame_id);
        return;
    }

    if (strcmp(cmd, "input.key") == 0) {
        if (!check_action_guard(api, sock, id)) {
            return;
        }
        int64_t keycode = 0, meta_state = 0;
        json_get_i64(line, "keycode", &keycode);
        json_get_i64(line, "meta_state", &meta_state);

        bool ok = push_key(api->controller, AKEY_EVENT_ACTION_DOWN,
                           (enum android_keycode) keycode,
                           (enum android_metastate) meta_state);
        ok &= push_key(api->controller, AKEY_EVENT_ACTION_UP,
                       (enum android_keycode) keycode,
                       (enum android_metastate) meta_state);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    if (strcmp(cmd, "input.text") == 0) {
        char text[4096] = {0};
        if (!json_get_string(line, "text", text, sizeof(text))) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"MISSING_TEXT\"}",
                                 id);
            return;
        }
        bool clear = false;
        json_get_bool(line, "clear", &clear);

        char method[16] = "auto";
        json_get_string(line, "method", method, sizeof(method));

        bool ok = true;
        if (clear) {
            // Select all (Ctrl+A) and delete
            ok &= push_key(api->controller, AKEY_EVENT_ACTION_DOWN,
                           AKEYCODE_A, AMETA_CTRL_ON);
            ok &= push_key(api->controller, AKEY_EVENT_ACTION_UP,
                           AKEYCODE_A, AMETA_CTRL_ON);
            ok &= push_key(api->controller, AKEY_EVENT_ACTION_DOWN,
                           AKEYCODE_DEL, AMETA_NONE);
            ok &= push_key(api->controller, AKEY_EVENT_ACTION_UP,
                           AKEYCODE_DEL, AMETA_NONE);
        }

        if (strcmp(method, "inject") == 0
                || (strcmp(method, "auto") == 0
                    && strlen(text) <= SC_CONTROL_MSG_INJECT_TEXT_MAX_LENGTH)) {
            struct sc_control_msg msg;
            msg.type = SC_CONTROL_MSG_TYPE_INJECT_TEXT;
            msg.inject_text.text = strdup(text);
            ok &= (msg.inject_text.text != NULL)
                && sc_controller_push_msg(api->controller, &msg);
        } else {
            ok &= push_clipboard(api->controller, text, true);
        }

        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    if (strcmp(cmd, "clip.set") == 0) {
        char text[8192] = {0};
        if (!json_get_string(line, "text", text, sizeof(text))) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"MISSING_TEXT\"}",
                                 id);
            return;
        }
        bool paste = false;
        json_get_bool(line, "paste", &paste);
        bool ok = push_clipboard(api->controller, text, paste);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    if (strcmp(cmd, "app.start") == 0) {
        char pkg[256] = {0};
        if (!json_get_string(line, "package", pkg, sizeof(pkg))) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"MISSING_PACKAGE\"}",
                                 id);
            return;
        }
        if (!sc_agent_policy_is_package_allowed(&api->policy, pkg)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"POLICY_DENIED\","
                                 "\"package\":\"%s\"}",
                                 id, pkg);
            return;
        }
        if (sc_agent_policy_needs_confirm(&api->policy, pkg)) {
            send_json_and_binary(api, sock, NULL, 0,
                                 "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"CONFIRM_REQUIRED\","
                                 "\"package\":\"%s\"}",
                                 id, pkg);
            return;
        }

        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_START_APP;
        msg.start_app.name = strdup(pkg);
        bool ok = (msg.start_app.name != NULL)
                && sc_controller_push_msg(api->controller, &msg);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    if (strcmp(cmd, "display.rotate") == 0) {
        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_ROTATE_DEVICE;
        bool ok = sc_controller_push_msg(api->controller, &msg);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    if (strcmp(cmd, "display.resize") == 0) {
        int64_t w = 0, h = 0;
        json_get_i64(line, "width", &w);
        json_get_i64(line, "height", &h);
        sc_controller_resize_display(api->controller, (uint16_t) w, (uint16_t) h);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":true}", id);
        return;
    }

    if (strcmp(cmd, "screen.power") == 0) {
        bool on = true;
        json_get_bool(line, "on", &on);
        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_SET_DISPLAY_POWER;
        msg.set_display_power.on = on;
        bool ok = sc_controller_push_msg(api->controller, &msg);
        send_json_and_binary(api, sock, NULL, 0,
                             "{\"id\":%" PRIi64 ",\"ok\":%s}",
                             id, ok ? "true" : "false");
        return;
    }

    send_json_and_binary(api, sock, NULL, 0,
                         "{\"id\":%" PRIi64 ",\"ok\":false,\"error\":\"UNKNOWN_CMD\",\"cmd\":\"%s\"}",
                         id, cmd);
}

static void
serve_client(struct sc_agent_api *api, sc_socket sock) {
    net_set_tcp_nodelay(sock, true);

    char *line = malloc(SC_AGENT_MAX_LINE_LEN);
    if (!line) {
        LOG_OOM();
        return;
    }

    size_t len = 0;
    char recv_buf[4096];

    for (;;) {
        sc_mutex_lock(&api->state_mutex);
        bool stop = api->stopped;
        sc_mutex_unlock(&api->state_mutex);
        if (stop) {
            break;
        }

        ssize_t r = net_recv(sock, recv_buf, sizeof(recv_buf));
        if (r <= 0) {
            break;
        }

        for (ssize_t i = 0; i < r; ++i) {
            char c = recv_buf[i];
            if (c == '\n') {
                if (len > 0) {
                    line[len] = '\0';
                    handle_command(api, sock, line);
                    len = 0;
                }
            } else if (c != '\r') {
                if (len + 1 < SC_AGENT_MAX_LINE_LEN) {
                    line[len++] = c;
                }
            }
        }
    }

    free(line);
}

static int
run_server(void *data) {
    struct sc_agent_api *api = data;

    LOGI("Agent API listening on port %u (protocol v%d)",
         api->bind_port, SC_AGENT_PROTOCOL_VERSION);
    printf("AGENT_API_READY port=%u token=%s\n", api->bind_port, api->token);
    fflush(stdout);

    for (;;) {
        sc_mutex_lock(&api->state_mutex);
        bool stop = api->stopped;
        sc_mutex_unlock(&api->state_mutex);
        if (stop) {
            break;
        }

        sc_socket client = net_accept(api->listen_socket);
        if (client == SC_SOCKET_NONE) {
            break;
        }

        sc_mutex_lock(&api->state_mutex);
        api->client_socket = client;
        api->client_authed = false;
        sc_mutex_unlock(&api->state_mutex);

        LOGI("Agent API client connected");
        serve_client(api, client);
        LOGI("Agent API client disconnected");

        sc_mutex_lock(&api->state_mutex);
        api->client_socket = SC_SOCKET_NONE;
        api->client_authed = false;
        sc_mutex_unlock(&api->state_mutex);

        net_close(client);
    }

    return 0;
}

bool
sc_agent_api_init(struct sc_agent_api *api,
                  const struct sc_agent_api_params *params) {
    memset(api, 0, sizeof(*api));
    api->listen_socket = SC_SOCKET_NONE;
    api->client_socket = SC_SOCKET_NONE;
    api->controller = params->controller;

    if (!parse_bind_spec(params->bind_spec, &api->bind_addr, &api->bind_port)) {
        LOGE("Invalid --agent-api value: %s (expected [host:]port)",
             params->bind_spec ? params->bind_spec : "(null)");
        return false;
    }

    if (params->token && *params->token) {
        snprintf(api->token, sizeof(api->token), "%s", params->token);
    } else {
        generate_token(api->token);
    }

    if (params->serial && *params->serial) {
        snprintf(api->serial, sizeof(api->serial), "%s", params->serial);
    }

    if (!sc_agent_policy_init(&api->policy,
                              params->allow_packages,
                              params->deny_packages)) {
        return false;
    }
    if (params->policy_file && *params->policy_file) {
        sc_agent_policy_load_file(&api->policy, params->policy_file);
    }

    if (!sc_agent_hud_init(&api->hud)) {
        sc_agent_policy_destroy(&api->policy);
        return false;
    }

    if (!sc_agent_clip_buffer_init(&api->clip_buffer,
                                   SC_AGENT_CLIP_DEFAULT_SEC,
                                   SC_AGENT_CLIP_MAX_BYTES)) {
        sc_agent_hud_destroy(&api->hud);
        sc_agent_policy_destroy(&api->policy);
        return false;
    }

    if (!sc_mutex_init(&api->send_mutex)) {
        sc_agent_policy_destroy(&api->policy);
        return false;
    }
    if (!sc_mutex_init(&api->state_mutex)) {
        sc_mutex_destroy(&api->send_mutex);
        sc_agent_policy_destroy(&api->policy);
        return false;
    }
    if (!sc_cond_init(&api->reply_cond)) {
        sc_mutex_destroy(&api->state_mutex);
        sc_mutex_destroy(&api->send_mutex);
        sc_agent_policy_destroy(&api->policy);
        return false;
    }

    if (!sc_agent_frame_store_init(&api->frame_store, on_frame_changed, api)) {
        sc_cond_destroy(&api->reply_cond);
        sc_mutex_destroy(&api->state_mutex);
        sc_mutex_destroy(&api->send_mutex);
        sc_agent_policy_destroy(&api->policy);
        return false;
    }

    return true;
}

bool
sc_agent_api_start(struct sc_agent_api *api) {
    api->listen_socket = net_socket();
    if (api->listen_socket == SC_SOCKET_NONE) {
        LOGE("Agent API: failed to create socket");
        return false;
    }

    if (!net_listen(api->listen_socket, api->bind_addr, api->bind_port, 4)) {
        LOGE("Agent API: failed to listen on port %u", api->bind_port);
        net_close(api->listen_socket);
        api->listen_socket = SC_SOCKET_NONE;
        return false;
    }

    if (!sc_thread_create(&api->thread, run_server, "agent-api", api)) {
        LOGE("Agent API: failed to start server thread");
        net_close(api->listen_socket);
        api->listen_socket = SC_SOCKET_NONE;
        return false;
    }

    return true;
}

void
sc_agent_api_stop(struct sc_agent_api *api) {
    sc_mutex_lock(&api->state_mutex);
    api->stopped = true;
    sc_socket client = api->client_socket;
    sc_cond_broadcast(&api->reply_cond);
    sc_mutex_unlock(&api->state_mutex);

    if (api->controller) {
        sc_controller_configure_agent(api->controller, NULL, NULL);
    }

    sc_agent_frame_store_stop(&api->frame_store);
    if (client != SC_SOCKET_NONE) {
        net_interrupt(client);
    }
    if (api->listen_socket != SC_SOCKET_NONE) {
        net_interrupt(api->listen_socket);
    }
}

void
sc_agent_api_join(struct sc_agent_api *api) {
    sc_thread_join(&api->thread, NULL);
}

void
sc_agent_api_destroy(struct sc_agent_api *api) {
    if (api->listen_socket != SC_SOCKET_NONE) {
        net_close(api->listen_socket);
        api->listen_socket = SC_SOCKET_NONE;
    }
    sc_agent_frame_store_destroy(&api->frame_store);
    sc_agent_clip_buffer_destroy(&api->clip_buffer);
    sc_agent_hud_destroy(&api->hud);
    free(api->last_ui_json);
    api->last_ui_json = NULL;
    sc_cond_destroy(&api->reply_cond);
    sc_mutex_destroy(&api->state_mutex);
    sc_mutex_destroy(&api->send_mutex);
    sc_agent_policy_destroy(&api->policy);
}
