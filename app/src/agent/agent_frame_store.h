#ifndef SC_AGENT_FRAME_STORE_H
#define SC_AGENT_FRAME_STORE_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>

#include "agent/agent_frame_diff.h"
#include "trait/frame_sink.h"
#include "util/thread.h"
#include "util/tick.h"

enum sc_agent_frame_format {
    SC_AGENT_FRAME_FORMAT_MJPEG,
    SC_AGENT_FRAME_FORMAT_RAW_NV12,
    SC_AGENT_FRAME_FORMAT_RAW_Y,
};

struct sc_agent_frame_meta {
    uint64_t frame_id;
    int64_t ts_ms;
    uint32_t width;
    uint32_t height;
    float changed_ratio;
    struct sc_agent_roi roi;
};

typedef void (*sc_agent_frame_changed_cb)(const struct sc_agent_frame_meta *meta,
                                          void *userdata);

struct sc_agent_frame_store {
    struct sc_frame_sink frame_sink; // frame sink trait

    sc_mutex mutex;
    sc_cond cond;

    AVFrame *latest_frame; // CPU-accessible frame (YUV420P/NV12/etc.)
    AVFrame *sw_tmp;       // scratch buffer for hwframe transfer
    struct sc_agent_frame_diff diff;

    struct sc_agent_frame_meta meta;
    sc_tick last_change_tick;
    bool has_frame;
    bool stopped;

    // Reusable MJPEG encoder context (lazy-initialized)
    AVCodecContext *mjpeg_ctx;
    AVFrame *mjpeg_frame;
    AVPacket *mjpeg_pkt;
    int mjpeg_w;
    int mjpeg_h;
    int mjpeg_quality;
    int64_t mjpeg_pts;

    sc_agent_frame_changed_cb on_changed;
    void *on_changed_userdata;
};

bool
sc_agent_frame_store_init(struct sc_agent_frame_store *store,
                          sc_agent_frame_changed_cb on_changed,
                          void *on_changed_userdata);

void
sc_agent_frame_store_stop(struct sc_agent_frame_store *store);

void
sc_agent_frame_store_destroy(struct sc_agent_frame_store *store);

bool
sc_agent_frame_store_get_meta(struct sc_agent_frame_store *store,
                              struct sc_agent_frame_meta *out_meta);

bool
sc_agent_frame_store_wait_change(struct sc_agent_frame_store *store,
                                 uint64_t since_frame_id,
                                 uint32_t timeout_ms,
                                 float min_diff,
                                 struct sc_agent_frame_meta *out_meta);

bool
sc_agent_frame_store_wait_stable(struct sc_agent_frame_store *store,
                                 uint32_t quiet_ms,
                                 uint32_t timeout_ms,
                                 float max_diff,
                                 struct sc_agent_frame_meta *out_meta);

/**
 * Grab and encode the latest frame into a heap-allocated buffer (*out_buf).
 * Caller must free(*out_buf).
 */
bool
sc_agent_frame_store_grab(struct sc_agent_frame_store *store,
                          enum sc_agent_frame_format format,
                          int quality,
                          struct sc_agent_frame_meta *out_meta,
                          uint8_t **out_buf,
                          size_t *out_len);

#endif
