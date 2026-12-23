#ifndef SC_AGENT_FRAME_DIFF_H
#define SC_AGENT_FRAME_DIFF_H

#include "common.h"

#include <stdbool.h>
#include <stdint.h>

#define SC_AGENT_DIFF_GRID_W 64
#define SC_AGENT_DIFF_GRID_H 64
#define SC_AGENT_DIFF_CELL_THRESHOLD 8 // mean luma delta (0..255) to count a cell as changed

struct sc_agent_roi {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
};

struct sc_agent_diff_result {
    float changed_ratio; // 0.0 .. 1.0 fraction of grid cells changed
    struct sc_agent_roi roi; // pixel bbox of changed area (w=h=0 if unchanged)
};

struct sc_agent_frame_diff {
    uint8_t prev_grid[SC_AGENT_DIFF_GRID_W * SC_AGENT_DIFF_GRID_H];
    uint8_t curr_grid[SC_AGENT_DIFF_GRID_W * SC_AGENT_DIFF_GRID_H];
    uint32_t last_width;
    uint32_t last_height;
    bool has_prev;
};

void
sc_agent_frame_diff_init(struct sc_agent_frame_diff *diff);

void
sc_agent_frame_diff_reset(struct sc_agent_frame_diff *diff);

/**
 * Downsample the luma plane (Y) of a CPU-accessible frame (YUV420P / NV12 /
 * GRAY8 / etc. where data[0] is luma with stride linesize[0]) and compute
 * diff vs the previous frame.
 */
struct sc_agent_diff_result
sc_agent_frame_diff_update(struct sc_agent_frame_diff *diff,
                           const uint8_t *y_plane,
                           int y_stride,
                           uint32_t width,
                           uint32_t height);

#endif
