#include "agent/agent_clip_buffer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"

#define DOWNCAST(SINK) \
    container_of(SINK, struct sc_agent_clip_buffer, packet_sink)

static void
clear_packets_locked(struct sc_agent_clip_buffer *buf) {
    struct sc_agent_clip_pkt *cur = buf->head;
    while (cur) {
        struct sc_agent_clip_pkt *next = cur->next;
        free(cur->data);
        free(cur);
        cur = next;
    }
    buf->head = NULL;
    buf->tail = NULL;
    buf->total_bytes = 0;
    buf->packet_count = 0;
}

static void
evict_old_locked(struct sc_agent_clip_buffer *buf, sc_tick now) {
    sc_tick cutoff = now - buf->max_duration;
    while (buf->head && (buf->total_bytes > buf->max_bytes || buf->head->ts < cutoff)) {
        struct sc_agent_clip_pkt *old = buf->head;
        buf->head = old->next;
        if (!buf->head) {
            buf->tail = NULL;
        }
        buf->total_bytes -= old->size;
        buf->packet_count--;
        free(old->data);
        free(old);
    }
}

static bool
clip_sink_open(struct sc_packet_sink *sink,
               const AVCodecParameters *params,
               const struct sc_stream_session *session) {
    (void) session;
    struct sc_agent_clip_buffer *buf = DOWNCAST(sink);
    sc_mutex_lock(&buf->mutex);
    buf->codec_id = params->codec_id;
    free(buf->extradata);
    buf->extradata = NULL;
    buf->extradata_size = 0;
    if (params->extradata && params->extradata_size > 0) {
        buf->extradata = malloc((size_t) params->extradata_size);
        if (buf->extradata) {
            memcpy(buf->extradata, params->extradata, (size_t) params->extradata_size);
            buf->extradata_size = (size_t) params->extradata_size;
        }
    }
    clear_packets_locked(buf);
    sc_mutex_unlock(&buf->mutex);
    return true;
}

static void
clip_sink_close(struct sc_packet_sink *sink) {
    (void) sink;
}

static enum sc_sink_result
clip_sink_push(struct sc_packet_sink *sink, const AVPacket *packet) {
    if (!packet || !packet->data || packet->size <= 0) {
        return SC_SINK_OK;
    }

    struct sc_agent_clip_buffer *buf = DOWNCAST(sink);
    size_t sz = (size_t) packet->size;
    if (sz > buf->max_bytes) {
        return SC_SINK_OK;
    }

    struct sc_agent_clip_pkt *node = malloc(sizeof(*node));
    uint8_t *copy = malloc(sz);
    if (!node || !copy) {
        free(node);
        free(copy);
        LOG_OOM();
        return SC_SINK_OK;
    }
    memcpy(copy, packet->data, sz);
    node->data = copy;
    node->size = sz;
    node->ts = sc_tick_now();
    node->is_key = (packet->flags & AV_PKT_FLAG_KEY) != 0;
    node->next = NULL;

    sc_mutex_lock(&buf->mutex);
    if (buf->tail) {
        buf->tail->next = node;
    } else {
        buf->head = node;
    }
    buf->tail = node;
    buf->total_bytes += sz;
    buf->packet_count++;
    evict_old_locked(buf, node->ts);
    sc_mutex_unlock(&buf->mutex);
    return SC_SINK_OK;
}

static enum sc_sink_result
clip_sink_push_session(struct sc_packet_sink *sink,
                       const struct sc_stream_session *session) {
    (void) sink;
    (void) session;
    return SC_SINK_OK;
}

static const struct sc_packet_sink_ops clip_sink_ops = {
    .open = clip_sink_open,
    .close = clip_sink_close,
    .push = clip_sink_push,
    .push_session = clip_sink_push_session,
};

bool
sc_agent_clip_buffer_init(struct sc_agent_clip_buffer *buf,
                          uint32_t max_seconds,
                          size_t max_bytes) {
    memset(buf, 0, sizeof(*buf));
    if (!sc_mutex_init(&buf->mutex)) {
        return false;
    }
    buf->packet_sink.ops = &clip_sink_ops;
    buf->max_duration = SC_TICK_FROM_SEC(max_seconds ? max_seconds : SC_AGENT_CLIP_DEFAULT_SEC);
    buf->max_bytes = max_bytes ? max_bytes : SC_AGENT_CLIP_MAX_BYTES;
    return true;
}

void
sc_agent_clip_buffer_destroy(struct sc_agent_clip_buffer *buf) {
    sc_mutex_lock(&buf->mutex);
    clear_packets_locked(buf);
    free(buf->extradata);
    buf->extradata = NULL;
    buf->extradata_size = 0;
    sc_mutex_unlock(&buf->mutex);
    sc_mutex_destroy(&buf->mutex);
}

bool
sc_agent_clip_buffer_save(struct sc_agent_clip_buffer *buf,
                          const char *path,
                          uint32_t last_seconds,
                          size_t *out_bytes,
                          uint32_t *out_packets) {
    if (!path || !*path) {
        return false;
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        LOGE("Agent clip: could not open output file: %s", path);
        return false;
    }

    sc_tick cutoff = last_seconds > 0
                   ? sc_tick_now() - SC_TICK_FROM_SEC(last_seconds)
                   : 0;
    size_t written = 0;
    uint32_t count = 0;

    sc_mutex_lock(&buf->mutex);

    // Find the first keyframe at or after cutoff (fallback to first keyframe in buffer)
    struct sc_agent_clip_pkt *start = NULL;
    struct sc_agent_clip_pkt *first_key = NULL;
    for (struct sc_agent_clip_pkt *p = buf->head; p; p = p->next) {
        if (p->is_key && !first_key) {
            first_key = p;
        }
        if (p->is_key && p->ts >= cutoff) {
            start = p;
            break;
        }
    }
    if (!start) {
        start = first_key ? first_key : buf->head;
    }

    if (buf->extradata && buf->extradata_size > 0) {
        written += fwrite(buf->extradata, 1, buf->extradata_size, fp);
    }

    for (struct sc_agent_clip_pkt *p = start; p; p = p->next) {
        written += fwrite(p->data, 1, p->size, fp);
        count++;
    }

    sc_mutex_unlock(&buf->mutex);
    fclose(fp);

    if (out_bytes) {
        *out_bytes = written;
    }
    if (out_packets) {
        *out_packets = count;
    }
    return count > 0;
}
