#ifndef SC_AGENT_CLIP_BUFFER_H
#define SC_AGENT_CLIP_BUFFER_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "trait/packet_sink.h"
#include "util/thread.h"
#include "util/tick.h"

#define SC_AGENT_CLIP_MAX_BYTES (16 * 1024 * 1024) // 16 MB RAM cap
#define SC_AGENT_CLIP_DEFAULT_SEC 30

struct sc_agent_clip_pkt {
    uint8_t *data;
    size_t size;
    sc_tick ts;
    bool is_key;
    struct sc_agent_clip_pkt *next;
};

struct sc_agent_clip_buffer {
    struct sc_packet_sink packet_sink; // packet sink trait

    sc_mutex mutex;
    uint8_t *extradata;
    size_t extradata_size;
    enum AVCodecID codec_id;

    struct sc_agent_clip_pkt *head;
    struct sc_agent_clip_pkt *tail;
    size_t total_bytes;
    size_t max_bytes;
    sc_tick max_duration;
    uint32_t packet_count;
};

bool
sc_agent_clip_buffer_init(struct sc_agent_clip_buffer *buf,
                          uint32_t max_seconds,
                          size_t max_bytes);

void
sc_agent_clip_buffer_destroy(struct sc_agent_clip_buffer *buf);

/**
 * Save the last `last_seconds` of encoded video (starting at the earliest
 * keyframe in range, prepended with SPS/PPS extradata) directly to `path`
 * without re-encoding.
 */
bool
sc_agent_clip_buffer_save(struct sc_agent_clip_buffer *buf,
                          const char *path,
                          uint32_t last_seconds,
                          size_t *out_bytes,
                          uint32_t *out_packets);

#endif
