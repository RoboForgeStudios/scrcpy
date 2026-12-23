#include "agent/agent_frame_diff.h"

#include <stdlib.h>
#include <string.h>

void
sc_agent_frame_diff_init(struct sc_agent_frame_diff *diff) {
    memset(diff, 0, sizeof(*diff));
}

void
sc_agent_frame_diff_reset(struct sc_agent_frame_diff *diff) {
    diff->has_prev = false;
    diff->last_width = 0;
    diff->last_height = 0;
}

static void
downsample_luma(const uint8_t *y_plane, int y_stride,
                uint32_t width, uint32_t height,
                uint8_t out_grid[SC_AGENT_DIFF_GRID_W * SC_AGENT_DIFF_GRID_H]) {
    for (uint32_t gy = 0; gy < SC_AGENT_DIFF_GRID_H; ++gy) {
        uint32_t y0 = (gy * height) / SC_AGENT_DIFF_GRID_H;
        uint32_t y1 = ((gy + 1) * height) / SC_AGENT_DIFF_GRID_H;
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        if (y1 > height) {
            y1 = height;
        }

        // Sample up to 4 rows per cell to stay sub-millisecond on 1080p+
        uint32_t row_step = (y1 - y0) > 4 ? (y1 - y0) / 4 : 1;

        for (uint32_t gx = 0; gx < SC_AGENT_DIFF_GRID_W; ++gx) {
            uint32_t x0 = (gx * width) / SC_AGENT_DIFF_GRID_W;
            uint32_t x1 = ((gx + 1) * width) / SC_AGENT_DIFF_GRID_W;
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            if (x1 > width) {
                x1 = width;
            }

            uint32_t col_step = (x1 - x0) > 4 ? (x1 - x0) / 4 : 1;

            uint32_t sum = 0;
            uint32_t samples = 0;
            for (uint32_t y = y0; y < y1; y += row_step) {
                const uint8_t *row = y_plane + (size_t) y * (size_t) y_stride;
                for (uint32_t x = x0; x < x1; x += col_step) {
                    sum += row[x];
                    ++samples;
                }
            }

            out_grid[gy * SC_AGENT_DIFF_GRID_W + gx] =
                samples > 0 ? (uint8_t) (sum / samples) : 0;
        }
    }
}

struct sc_agent_diff_result
sc_agent_frame_diff_update(struct sc_agent_frame_diff *diff,
                           const uint8_t *y_plane,
                           int y_stride,
                           uint32_t width,
                           uint32_t height) {
    struct sc_agent_diff_result res = {0};
    if (!y_plane || y_stride <= 0 || width == 0 || height == 0) {
        return res;
    }

    downsample_luma(y_plane, y_stride, width, height, diff->curr_grid);

    if (!diff->has_prev || diff->last_width != width || diff->last_height != height) {
        memcpy(diff->prev_grid, diff->curr_grid, sizeof(diff->prev_grid));
        diff->has_prev = true;
        diff->last_width = width;
        diff->last_height = height;
        res.changed_ratio = 1.0f;
        res.roi.x = 0;
        res.roi.y = 0;
        res.roi.w = width;
        res.roi.h = height;
        return res;
    }

    uint32_t changed_cells = 0;
    uint32_t min_gx = SC_AGENT_DIFF_GRID_W;
    uint32_t min_gy = SC_AGENT_DIFF_GRID_H;
    uint32_t max_gx = 0;
    uint32_t max_gy = 0;

    for (uint32_t gy = 0; gy < SC_AGENT_DIFF_GRID_H; ++gy) {
        for (uint32_t gx = 0; gx < SC_AGENT_DIFF_GRID_W; ++gx) {
            size_t idx = gy * SC_AGENT_DIFF_GRID_W + gx;
            int delta = (int) diff->curr_grid[idx] - (int) diff->prev_grid[idx];
            if (delta < 0) {
                delta = -delta;
            }
            if (delta >= SC_AGENT_DIFF_CELL_THRESHOLD) {
                ++changed_cells;
                if (gx < min_gx) min_gx = gx;
                if (gy < min_gy) min_gy = gy;
                if (gx > max_gx) max_gx = gx;
                if (gy > max_gy) max_gy = gy;
            }
        }
    }

    memcpy(diff->prev_grid, diff->curr_grid, sizeof(diff->prev_grid));

    res.changed_ratio = (float) changed_cells
                      / (float) (SC_AGENT_DIFF_GRID_W * SC_AGENT_DIFF_GRID_H);

    if (changed_cells > 0) {
        uint32_t x0 = (min_gx * width) / SC_AGENT_DIFF_GRID_W;
        uint32_t y0 = (min_gy * height) / SC_AGENT_DIFF_GRID_H;
        uint32_t x1 = ((max_gx + 1) * width) / SC_AGENT_DIFF_GRID_W;
        uint32_t y1 = ((max_gy + 1) * height) / SC_AGENT_DIFF_GRID_H;
        if (x1 > width) x1 = width;
        if (y1 > height) y1 = height;
        res.roi.x = x0;
        res.roi.y = y0;
        res.roi.w = x1 > x0 ? x1 - x0 : 0;
        res.roi.h = y1 > y0 ? y1 - y0 : 0;
    }

    return res;
}
