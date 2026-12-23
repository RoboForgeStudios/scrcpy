#ifndef SC_AGENT_HUD_H
#define SC_AGENT_HUD_H

#include "common.h"

#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#include "util/thread.h"
#include "util/tick.h"

#define SC_AGENT_HUD_MAX_MARKS 16

enum sc_agent_hud_mark_type {
    SC_AGENT_HUD_MARK_TAP,
    SC_AGENT_HUD_MARK_SWIPE,
};

struct sc_agent_hud_mark {
    enum sc_agent_hud_mark_type type;
    float x1, y1; // normalized 0..1 device coords
    float x2, y2; // used for SWIPE
    sc_tick created_at;
    sc_tick duration;
};

struct sc_agent_hud {
    sc_mutex mutex;
    bool paused;
    bool active;
    struct sc_agent_hud_mark marks[SC_AGENT_HUD_MAX_MARKS];
    uint32_t next_idx;
};

bool
sc_agent_hud_init(struct sc_agent_hud *hud);

void
sc_agent_hud_destroy(struct sc_agent_hud *hud);

void
sc_agent_hud_set_paused(struct sc_agent_hud *hud, bool paused);

void
sc_agent_hud_record_tap(struct sc_agent_hud *hud,
                        int32_t x, int32_t y,
                        uint32_t width, uint32_t height);

void
sc_agent_hud_record_swipe(struct sc_agent_hud *hud,
                          int32_t x1, int32_t y1,
                          int32_t x2, int32_t y2,
                          uint32_t width, uint32_t height);

/**
 * Draw Ghost Cursor tap ripples, swipe trails, and status pill over the
 * rendered device frame inside the SDL3 mirror window.
 */
void
sc_agent_hud_render(struct sc_agent_hud *hud,
                    SDL_Renderer *renderer,
                    const SDL_FRect *content_rect);

#endif
