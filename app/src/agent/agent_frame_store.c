#include "agent/agent_frame_store.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>

#include "util/log.h"

#define DOWNCAST(SINK) \
    container_of(SINK, struct sc_agent_frame_store, frame_sink)

static void
close_mjpeg_locked(struct sc_agent_frame_store *store) {
    if (store->mjpeg_pkt) {
        av_packet_free(&store->mjpeg_pkt);
    }
    if (store->mjpeg_frame) {
        av_frame_free(&store->mjpeg_frame);
    }
    if (store->mjpeg_ctx) {
        avcodec_free_context(&store->mjpeg_ctx);
    }
    store->mjpeg_w = 0;
    store->mjpeg_h = 0;
    store->mjpeg_quality = 0;
    store->mjpeg_pts = 0;
}

static bool
ensure_mjpeg_locked(struct sc_agent_frame_store *store, int w, int h, int quality) {
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;

    if (store->mjpeg_ctx && store->mjpeg_w == w && store->mjpeg_h == h) {
        store->mjpeg_quality = quality;
        return true;
    }

    close_mjpeg_locked(store);

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!codec) {
        LOGE("Agent: MJPEG encoder not available in libavcodec");
        return false;
    }

    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx) {
        LOG_OOM();
        return false;
    }

    ctx->width = w;
    ctx->height = h;
    ctx->time_base = (AVRational) {1, 30};
    ctx->pix_fmt = AV_PIX_FMT_YUVJ420P;
    ctx->flags |= AV_CODEC_FLAG_QSCALE;
    ctx->color_range = AVCOL_RANGE_JPEG;
    ctx->thread_count = 1;

    if (avcodec_open2(ctx, codec, NULL) < 0) {
        LOGE("Agent: Could not open MJPEG encoder (%dx%d)", w, h);
        avcodec_free_context(&ctx);
        return false;
    }

    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    if (!frame || !pkt) {
        LOG_OOM();
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
        return false;
    }

    frame->format = AV_PIX_FMT_YUVJ420P;
    frame->width = w;
    frame->height = h;
    if (av_frame_get_buffer(frame, 32) < 0) {
        LOGE("Agent: Could not allocate MJPEG frame buffer");
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
        return false;
    }

    store->mjpeg_ctx = ctx;
    store->mjpeg_frame = frame;
    store->mjpeg_pkt = pkt;
    store->mjpeg_w = w;
    store->mjpeg_h = h;
    store->mjpeg_quality = quality;
    return true;
}

static bool
copy_to_yuvj420p(const AVFrame *src, AVFrame *dst) {
    if (av_frame_make_writable(dst) < 0) {
        return false;
    }

    int w = src->width;
    int h = src->height;
    int cw = (w + 1) / 2;
    int ch = (h + 1) / 2;

    if (src->format == AV_PIX_FMT_YUV420P || src->format == AV_PIX_FMT_YUVJ420P) {
        for (int y = 0; y < h; ++y) {
            memcpy(dst->data[0] + (size_t) y * (size_t) dst->linesize[0],
                   src->data[0] + (size_t) y * (size_t) src->linesize[0],
                   (size_t) w);
        }
        for (int y = 0; y < ch; ++y) {
            memcpy(dst->data[1] + (size_t) y * (size_t) dst->linesize[1],
                   src->data[1] + (size_t) y * (size_t) src->linesize[1],
                   (size_t) cw);
            memcpy(dst->data[2] + (size_t) y * (size_t) dst->linesize[2],
                   src->data[2] + (size_t) y * (size_t) src->linesize[2],
                   (size_t) cw);
        }
        return true;
    }

    if (src->format == AV_PIX_FMT_NV12) {
        for (int y = 0; y < h; ++y) {
            memcpy(dst->data[0] + (size_t) y * (size_t) dst->linesize[0],
                   src->data[0] + (size_t) y * (size_t) src->linesize[0],
                   (size_t) w);
        }
        for (int y = 0; y < ch; ++y) {
            const uint8_t *uv = src->data[1] + (size_t) y * (size_t) src->linesize[1];
            uint8_t *u_dst = dst->data[1] + (size_t) y * (size_t) dst->linesize[1];
            uint8_t *v_dst = dst->data[2] + (size_t) y * (size_t) dst->linesize[2];
            for (int x = 0; x < cw; ++x) {
                u_dst[x] = uv[x * 2];
                v_dst[x] = uv[x * 2 + 1];
            }
        }
        return true;
    }

    LOGE("Agent: Unsupported source pixel format for MJPEG export: %d", src->format);
    return false;
}

static bool
encode_mjpeg_locked(struct sc_agent_frame_store *store,
                    int quality,
                    uint8_t **out_buf,
                    size_t *out_len) {
    const AVFrame *src = store->latest_frame;
    if (!src) {
        return false;
    }

    if (!ensure_mjpeg_locked(store, src->width, src->height, quality)) {
        return false;
    }

    if (!copy_to_yuvj420p(src, store->mjpeg_frame)) {
        return false;
    }

    // Map quality (1..100) to FFmpeg MJPEG qscale (31..2)
    int q = 2 + ((100 - quality) * 29) / 99;
    if (q < 2) q = 2;
    if (q > 31) q = 31;
    store->mjpeg_frame->quality = q * FF_QP2LAMBDA;
    store->mjpeg_frame->pts = ++store->mjpeg_pts;
    store->mjpeg_frame->pict_type = AV_PICTURE_TYPE_I;

    av_packet_unref(store->mjpeg_pkt);
    int ret = avcodec_send_frame(store->mjpeg_ctx, store->mjpeg_frame);
    if (ret < 0) {
        LOGE("Agent: avcodec_send_frame(MJPEG) failed: %d", ret);
        return false;
    }

    ret = avcodec_receive_packet(store->mjpeg_ctx, store->mjpeg_pkt);
    if (ret < 0 || store->mjpeg_pkt->size <= 0) {
        LOGE("Agent: avcodec_receive_packet(MJPEG) failed: %d", ret);
        return false;
    }

    size_t size = (size_t) store->mjpeg_pkt->size;
    uint8_t *buf = malloc(size);
    if (!buf) {
        LOG_OOM();
        av_packet_unref(store->mjpeg_pkt);
        return false;
    }
    memcpy(buf, store->mjpeg_pkt->data, size);
    av_packet_unref(store->mjpeg_pkt);

    *out_buf = buf;
    *out_len = size;
    return true;
}

static bool
export_raw_y_locked(struct sc_agent_frame_store *store,
                    uint8_t **out_buf,
                    size_t *out_len) {
    const AVFrame *src = store->latest_frame;
    if (!src || !src->data[0]) {
        return false;
    }
    size_t w = (size_t) src->width;
    size_t h = (size_t) src->height;
    size_t size = w * h;
    uint8_t *buf = malloc(size);
    if (!buf) {
        LOG_OOM();
        return false;
    }
    for (size_t y = 0; y < h; ++y) {
        memcpy(buf + y * w, src->data[0] + y * (size_t) src->linesize[0], w);
    }
    *out_buf = buf;
    *out_len = size;
    return true;
}

static bool
export_raw_nv12_locked(struct sc_agent_frame_store *store,
                       uint8_t **out_buf,
                       size_t *out_len) {
    const AVFrame *src = store->latest_frame;
    if (!src || !src->data[0]) {
        return false;
    }
    int w = src->width;
    int h = src->height;
    int cw = (w + 1) / 2;
    int ch = (h + 1) / 2;
    size_t y_size = (size_t) w * (size_t) h;
    size_t uv_size = (size_t) cw * 2 * (size_t) ch;
    uint8_t *buf = malloc(y_size + uv_size);
    if (!buf) {
        LOG_OOM();
        return false;
    }

    for (int y = 0; y < h; ++y) {
        memcpy(buf + (size_t) y * (size_t) w,
               src->data[0] + (size_t) y * (size_t) src->linesize[0],
               (size_t) w);
    }

    uint8_t *uv_dst = buf + y_size;
    if (src->format == AV_PIX_FMT_NV12) {
        size_t row_bytes = (size_t) cw * 2;
        for (int y = 0; y < ch; ++y) {
            memcpy(uv_dst + (size_t) y * row_bytes,
                   src->data[1] + (size_t) y * (size_t) src->linesize[1],
                   row_bytes);
        }
    } else if (src->format == AV_PIX_FMT_YUV420P || src->format == AV_PIX_FMT_YUVJ420P) {
        for (int y = 0; y < ch; ++y) {
            const uint8_t *u = src->data[1] + (size_t) y * (size_t) src->linesize[1];
            const uint8_t *v = src->data[2] + (size_t) y * (size_t) src->linesize[2];
            uint8_t *dst = uv_dst + (size_t) y * (size_t) cw * 2;
            for (int x = 0; x < cw; ++x) {
                dst[x * 2] = u[x];
                dst[x * 2 + 1] = v[x];
            }
        }
    } else {
        free(buf);
        LOGE("Agent: Unsupported source pixel format for raw_nv12 export: %d", src->format);
        return false;
    }

    *out_buf = buf;
    *out_len = y_size + uv_size;
    return true;
}

static bool
sc_agent_frame_sink_open(struct sc_frame_sink *sink,
                         const AVCodecContext *ctx,
                         const struct sc_stream_session *session) {
    (void) ctx;
    (void) session;
    struct sc_agent_frame_store *store = DOWNCAST(sink);
    sc_mutex_lock(&store->mutex);
    sc_agent_frame_diff_reset(&store->diff);
    sc_mutex_unlock(&store->mutex);
    return true;
}

static void
sc_agent_frame_sink_close(struct sc_frame_sink *sink) {
    struct sc_agent_frame_store *store = DOWNCAST(sink);
    sc_mutex_lock(&store->mutex);
    close_mjpeg_locked(store);
    sc_cond_broadcast(&store->cond);
    sc_mutex_unlock(&store->mutex);
}

static enum sc_sink_result
sc_agent_frame_sink_push(struct sc_frame_sink *sink, const AVFrame *frame) {
    struct sc_agent_frame_store *store = DOWNCAST(sink);

    const AVFrame *cpu_frame = frame;
    if (frame->hw_frames_ctx) {
        if (!store->sw_tmp) {
            store->sw_tmp = av_frame_alloc();
            if (!store->sw_tmp) {
                LOG_OOM();
                return SC_SINK_KO;
            }
        }
        av_frame_unref(store->sw_tmp);
        if (av_hwframe_transfer_data(store->sw_tmp, frame, 0) < 0) {
            LOGW("Agent: av_hwframe_transfer_data failed, dropping frame");
            return SC_SINK_OK;
        }
        cpu_frame = store->sw_tmp;
    }

    sc_tick now = sc_tick_now();
    struct sc_agent_frame_meta cb_meta;
    bool notify = false;
    sc_agent_frame_changed_cb cb = NULL;
    void *cb_userdata = NULL;

    sc_mutex_lock(&store->mutex);

    if (!store->latest_frame) {
        store->latest_frame = av_frame_alloc();
        if (!store->latest_frame) {
            LOG_OOM();
            sc_mutex_unlock(&store->mutex);
            return SC_SINK_KO;
        }
    }
    av_frame_unref(store->latest_frame);
    if (av_frame_ref(store->latest_frame, cpu_frame) < 0) {
        LOGW("Agent: av_frame_ref failed");
        sc_mutex_unlock(&store->mutex);
        return SC_SINK_OK;
    }

    struct sc_agent_diff_result d = sc_agent_frame_diff_update(
        &store->diff,
        store->latest_frame->data[0],
        store->latest_frame->linesize[0],
        (uint32_t) store->latest_frame->width,
        (uint32_t) store->latest_frame->height
    );

    store->has_frame = true;
    store->meta.frame_id += 1;
    store->meta.ts_ms = SC_TICK_TO_MS(now);
    store->meta.width = (uint32_t) store->latest_frame->width;
    store->meta.height = (uint32_t) store->latest_frame->height;
    store->meta.changed_ratio = d.changed_ratio;
    store->meta.roi = d.roi;

    if (d.changed_ratio > 0.0f) {
        store->last_change_tick = now;
        notify = (store->on_changed != NULL);
        cb = store->on_changed;
        cb_userdata = store->on_changed_userdata;
        cb_meta = store->meta;
    }

    sc_cond_broadcast(&store->cond);
    sc_mutex_unlock(&store->mutex);

    if (notify) {
        cb(&cb_meta, cb_userdata);
    }

    return SC_SINK_OK;
}

static enum sc_sink_result
sc_agent_frame_sink_push_session(struct sc_frame_sink *sink,
                                 const struct sc_stream_session *session) {
    (void) session;
    struct sc_agent_frame_store *store = DOWNCAST(sink);
    sc_mutex_lock(&store->mutex);
    sc_agent_frame_diff_reset(&store->diff);
    sc_mutex_unlock(&store->mutex);
    return SC_SINK_OK;
}

static const struct sc_frame_sink_ops frame_sink_ops = {
    .open = sc_agent_frame_sink_open,
    .close = sc_agent_frame_sink_close,
    .push = sc_agent_frame_sink_push,
    .push_session = sc_agent_frame_sink_push_session,
};

bool
sc_agent_frame_store_init(struct sc_agent_frame_store *store,
                          sc_agent_frame_changed_cb on_changed,
                          void *on_changed_userdata) {
    memset(store, 0, sizeof(*store));
    if (!sc_mutex_init(&store->mutex)) {
        return false;
    }
    if (!sc_cond_init(&store->cond)) {
        sc_mutex_destroy(&store->mutex);
        return false;
    }
    sc_agent_frame_diff_init(&store->diff);
    store->frame_sink.ops = &frame_sink_ops;
    store->on_changed = on_changed;
    store->on_changed_userdata = on_changed_userdata;
    store->last_change_tick = sc_tick_now();
    return true;
}

void
sc_agent_frame_store_stop(struct sc_agent_frame_store *store) {
    sc_mutex_lock(&store->mutex);
    store->stopped = true;
    sc_cond_broadcast(&store->cond);
    sc_mutex_unlock(&store->mutex);
}

void
sc_agent_frame_store_destroy(struct sc_agent_frame_store *store) {
    sc_mutex_lock(&store->mutex);
    close_mjpeg_locked(store);
    if (store->latest_frame) {
        av_frame_free(&store->latest_frame);
    }
    if (store->sw_tmp) {
        av_frame_free(&store->sw_tmp);
    }
    sc_mutex_unlock(&store->mutex);

    sc_cond_destroy(&store->cond);
    sc_mutex_destroy(&store->mutex);
}

bool
sc_agent_frame_store_get_meta(struct sc_agent_frame_store *store,
                              struct sc_agent_frame_meta *out_meta) {
    sc_mutex_lock(&store->mutex);
    bool ok = store->has_frame;
    if (ok && out_meta) {
        *out_meta = store->meta;
    }
    sc_mutex_unlock(&store->mutex);
    return ok;
}

bool
sc_agent_frame_store_wait_change(struct sc_agent_frame_store *store,
                                 uint64_t since_frame_id,
                                 uint32_t timeout_ms,
                                 float min_diff,
                                 struct sc_agent_frame_meta *out_meta) {
    sc_tick deadline = sc_tick_now() + SC_TICK_FROM_MS(timeout_ms);
    bool found = false;

    sc_mutex_lock(&store->mutex);
    while (!store->stopped) {
        if (store->has_frame && store->meta.frame_id > since_frame_id
                && store->meta.changed_ratio >= min_diff) {
            if (out_meta) {
                *out_meta = store->meta;
            }
            found = true;
            break;
        }
        if (!sc_cond_timedwait(&store->cond, &store->mutex, deadline)) {
            if (out_meta && store->has_frame) {
                *out_meta = store->meta;
            }
            break;
        }
    }
    sc_mutex_unlock(&store->mutex);
    return found;
}

bool
sc_agent_frame_store_wait_stable(struct sc_agent_frame_store *store,
                                 uint32_t quiet_ms,
                                 uint32_t timeout_ms,
                                 float max_diff,
                                 struct sc_agent_frame_meta *out_meta) {
    sc_tick now = sc_tick_now();
    sc_tick deadline = now + SC_TICK_FROM_MS(timeout_ms);
    sc_tick quiet_dur = SC_TICK_FROM_MS(quiet_ms);
    bool stable = false;
    sc_tick last_significant = now;

    sc_mutex_lock(&store->mutex);
    uint64_t last_seen = store->meta.frame_id;
    if (store->has_frame && store->meta.changed_ratio <= max_diff) {
        last_significant = store->last_change_tick;
    }

    while (!store->stopped) {
        now = sc_tick_now();
        if (store->has_frame && store->meta.frame_id != last_seen) {
            last_seen = store->meta.frame_id;
            if (store->meta.changed_ratio > max_diff) {
                last_significant = now;
            }
        }
        if (store->has_frame && (now - last_significant) >= quiet_dur) {
            if (out_meta) {
                *out_meta = store->meta;
            }
            stable = true;
            break;
        }
        if (now >= deadline) {
            if (out_meta && store->has_frame) {
                *out_meta = store->meta;
            }
            break;
        }

        sc_tick next_check = last_significant + quiet_dur;
        if (next_check > deadline) {
            next_check = deadline;
        }
        sc_cond_timedwait(&store->cond, &store->mutex, next_check);
    }
    sc_mutex_unlock(&store->mutex);
    return stable;
}

bool
sc_agent_frame_store_grab(struct sc_agent_frame_store *store,
                          enum sc_agent_frame_format format,
                          int quality,
                          struct sc_agent_frame_meta *out_meta,
                          uint8_t **out_buf,
                          size_t *out_len) {
    sc_mutex_lock(&store->mutex);
    if (!store->has_frame || !store->latest_frame) {
        sc_mutex_unlock(&store->mutex);
        return false;
    }

    bool ok = false;
    switch (format) {
        case SC_AGENT_FRAME_FORMAT_MJPEG:
            ok = encode_mjpeg_locked(store, quality, out_buf, out_len);
            break;
        case SC_AGENT_FRAME_FORMAT_RAW_NV12:
            ok = export_raw_nv12_locked(store, out_buf, out_len);
            break;
        case SC_AGENT_FRAME_FORMAT_RAW_Y:
            ok = export_raw_y_locked(store, out_buf, out_len);
            break;
    }

    if (ok && out_meta) {
        *out_meta = store->meta;
    }
    sc_mutex_unlock(&store->mutex);
    return ok;
}
