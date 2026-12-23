#include "agent/agent_hud.h"

#include <string.h>

#define SC_AGENT_HUD_TAP_DURATION_MS 650
#define SC_AGENT_HUD_SWIPE_DURATION_MS 900

bool
sc_agent_hud_init(struct sc_agent_hud *hud) {
    memset(hud, 0, sizeof(*hud));
    if (!sc_mutex_init(&hud->mutex)) {
        return false;
    }
    hud->active = true;
    return true;
}

void
sc_agent_hud_destroy(struct sc_agent_hud *hud) {
    sc_mutex_destroy(&hud->mutex);
}

void
sc_agent_hud_set_paused(struct sc_agent_hud *hud, bool paused) {
    sc_mutex_lock(&hud->mutex);
    hud->paused = paused;
    sc_mutex_unlock(&hud->mutex);
}

void
sc_agent_hud_record_tap(struct sc_agent_hud *hud,
                        int32_t x, int32_t y,
                        uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return;
    }
    sc_mutex_lock(&hud->mutex);
    struct sc_agent_hud_mark *m = &hud->marks[hud->next_idx % SC_AGENT_HUD_MAX_MARKS];
    hud->next_idx++;
    m->type = SC_AGENT_HUD_MARK_TAP;
    m->x1 = (float) x / (float) width;
    m->y1 = (float) y / (float) height;
    m->x2 = m->x1;
    m->y2 = m->y1;
    m->created_at = sc_tick_now();
    m->duration = SC_TICK_FROM_MS(SC_AGENT_HUD_TAP_DURATION_MS);
    sc_mutex_unlock(&hud->mutex);
}

void
sc_agent_hud_record_swipe(struct sc_agent_hud *hud,
                          int32_t x1, int32_t y1,
                          int32_t x2, int32_t y2,
                          uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return;
    }
    sc_mutex_lock(&hud->mutex);
    struct sc_agent_hud_mark *m = &hud->marks[hud->next_idx % SC_AGENT_HUD_MAX_MARKS];
    hud->next_idx++;
    m->type = SC_AGENT_HUD_MARK_SWIPE;
    m->x1 = (float) x1 / (float) width;
    m->y1 = (float) y1 / (float) height;
    m->x2 = (float) x2 / (float) width;
    m->y2 = (float) y2 / (float) height;
    m->created_at = sc_tick_now();
    m->duration = SC_TICK_FROM_MS(SC_AGENT_HUD_SWIPE_DURATION_MS);
    sc_mutex_unlock(&hud->mutex);
}

static void
draw_crosshair_box(SDL_Renderer *r, float cx, float cy, float radius, Uint8 alpha) {
    SDL_SetRenderDrawColor(r, 0, 229, 255, alpha);
    SDL_FRect box = {cx - radius, cy - radius, radius * 2.0f, radius * 2.0f};
    SDL_RenderRect(r, &box);
    SDL_RenderLine(r, cx - radius * 0.6f, cy, cx + radius * 0.6f, cy);
    SDL_RenderLine(r, cx, cy - radius * 0.6f, cx, cy + radius * 0.6f);
}

void
sc_agent_hud_render(struct sc_agent_hud *hud,
                    SDL_Renderer *renderer,
                    const SDL_FRect *content_rect) {
    if (!hud || !renderer || !content_rect || content_rect->w <= 0 || content_rect->h <= 0) {
        return;
    }

    sc_tick now = sc_tick_now();
    bool paused = false;
    struct sc_agent_hud_mark local[SC_AGENT_HUD_MAX_MARKS];

    sc_mutex_lock(&hud->mutex);
    paused = hud->paused;
    memcpy(local, hud->marks, sizeof(local));
    sc_mutex_unlock(&hud->mutex);

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    // Top-left status pill (emerald = AGENT ACTIVE, amber = PAUSED BY HUMAN)
    SDL_FRect pill_bg = {content_rect->x + 10.0f, content_rect->y + 10.0f, 18.0f, 18.0f};
    SDL_SetRenderDrawColor(renderer, 16, 16, 20, 180);
    SDL_RenderFillRect(renderer, &pill_bg);
    SDL_FRect pill_dot = {content_rect->x + 13.0f, content_rect->y + 13.0f, 12.0f, 12.0f};
    if (paused) {
        SDL_SetRenderDrawColor(renderer, 255, 179, 0, 240);
    } else {
        SDL_SetRenderDrawColor(renderer, 0, 230, 118, 240);
    }
    SDL_RenderFillRect(renderer, &pill_dot);

    // Thin border around frame indicating agent control state
    if (paused) {
        SDL_SetRenderDrawColor(renderer, 255, 179, 0, 140);
    } else {
        SDL_SetRenderDrawColor(renderer, 0, 229, 255, 110);
    }
    SDL_RenderRect(renderer, content_rect);

    for (size_t i = 0; i < SC_AGENT_HUD_MAX_MARKS; ++i) {
        const struct sc_agent_hud_mark *m = &local[i];
        if (m->created_at == 0 || m->duration <= 0) {
            continue;
        }
        sc_tick age = now - m->created_at;
        if (age < 0 || age >= m->duration) {
            continue;
        }
        float t = (float) age / (float) m->duration;
        Uint8 alpha = (Uint8) ((1.0f - t) * 235.0f);

        float px1 = content_rect->x + m->x1 * content_rect->w;
        float py1 = content_rect->y + m->y1 * content_rect->h;

        if (m->type == SC_AGENT_HUD_MARK_TAP) {
            float radius = 10.0f + t * 28.0f;
            draw_crosshair_box(renderer, px1, py1, radius, alpha);
        } else {
            float px2 = content_rect->x + m->x2 * content_rect->w;
            float py2 = content_rect->y + m->y2 * content_rect->h;
            SDL_SetRenderDrawColor(renderer, 0, 229, 255, alpha);
            SDL_RenderLine(renderer, px1, py1, px2, py2);
            SDL_RenderLine(renderer, px1 + 1.0f, py1, px2 + 1.0f, py2);
            draw_crosshair_box(renderer, px2, py2, 8.0f + t * 12.0f, alpha);
        }
    }
}
