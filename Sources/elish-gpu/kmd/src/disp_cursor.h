/* DPU cursor geometry and hardware state shared by the KMD display path. */
#pragma once

#include "disp_rotate.h"
#include "disp_mpo.h"

#define A650_CURSOR_SIZE 128u
#define A650_CURSOR_STRIDE (4u * A650_CURSOR_SIZE)
#define A650_CURSOR_BYTES (A650_CURSOR_STRIDE * A650_CURSOR_SIZE)
#define A650_CURSOR_POOL_BYTES (4u * A650_CURSOR_BYTES) /* two slots per target */
#define A650_CURSOR_COLOR 2u /* DXGK_POINTERFLAGS.Color */

typedef struct {
    uint32_t w, h, hot_x, hot_y;
    uint32_t pixels[A650_CURSOR_SIZE * A650_CURSOR_SIZE];
} A650_CURSOR_SHAPE;

typedef struct {
    int32_t x, y;
    uint32_t visible;
} A650_CURSOR_POS;

typedef struct {
    uint32_t sx, sy, dx, dy, w, h;
} A650_CURSOR_SLICE;

typedef struct {
    A650_CURSOR_SLICE slice[2];
    uint32_t mask; /* visible SSPPs, bit 0 left (or source split), bit 1 right */
} A650_CURSOR_PLAN;

static inline int a650_cursor_pool_valid(uint64_t pa)
{
    return pa && !(pa & 4095u) && pa <= 0x100000000ULL - A650_CURSOR_POOL_BYTES &&
           (pa >= 0x80000000ULL || pa <= 0x40000000ULL - A650_CURSOR_POOL_BYTES);
}

/* WDK d3dkmddi.h defines X/Y as the bitmap origin, already hotspot-adjusted.
 * Procedural (bit 1) only identifies the input source. Hide ignores X/Y. */
static inline void a650_cursor_move(A650_CURSOR_POS *pos, uint32_t flags, int32_t x, int32_t y)
{
    pos->visible = flags & 1u;
    if (pos->visible) {
        pos->x = x;
        pos->y = y;
    }
}

/* Only premultiplied A8R8G8B8. The mixer cannot implement destination XOR.
 * Bound the complete input span, including row padding, before reading it. */
static inline int a650_cursor_shape(A650_CURSOR_SHAPE *s, uint32_t flags, const uint8_t *src,
                                    uint32_t w, uint32_t h, uint32_t pitch,
                                    uint32_t hot_x, uint32_t hot_y)
{
    s->w = s->h = 0;
    if (flags != A650_CURSOR_COLOR || !src || !w || !h ||
        w > A650_CURSOR_SIZE || h > A650_CURSOR_SIZE || hot_x >= w || hot_y >= h ||
        pitch < w * 4u || pitch > A650_CURSOR_BYTES / h ||
        (uintptr_t)src > UINTPTR_MAX - (h - 1u) * pitch - w * 4u) return 0;

    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *p = src + y * pitch;
        for (uint32_t x = 0; x < w; ++x, p += 4)
            s->pixels[y * A650_CURSOR_SIZE + x] = p[0] | ((uint32_t)p[1] << 8) |
                ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    }
    s->w = w;
    s->h = h;
    s->hot_x = hot_x;
    s->hot_y = hot_y;
    return 1;
}

static inline void a650_cursor_rotate(int64_t *x, int64_t *y, uint32_t w, uint32_t h, uint32_t rot)
{
    int64_t u = *x, v = *y;
    switch (rot) {
    case A650_ROT_90:  *x = v; *y = w - 1LL - u; break;
    case A650_ROT_180: *x = w - 1LL - u; *y = h - 1LL - v; break;
    case A650_ROT_270: *x = h - 1LL - v; *y = u; break;
    }
}

static inline void a650_cursor_upload(uint32_t *dst, const A650_CURSOR_SHAPE *s, uint32_t rot)
{
    for (uint32_t y = 0; y < s->h; ++y)
        for (uint32_t x = 0; x < s->w; ++x) {
            int64_t dx = x, dy = y;
            a650_cursor_rotate(&dx, &dy, s->w, s->h, rot);
            dst[dy * A650_CURSOR_SIZE + dx] = s->pixels[y * A650_CURSOR_SIZE + x];
        }
}

static inline int64_t a650_cursor_scale(int64_t p, uint32_t n, uint32_t extent)
{
    /* Floor for negative origins as well. */
    return (p * extent - (p < 0 ? n - 1u : 0u)) / n;
}

/* DMA is 1:1. Map the hotspot through the same viewport as the primary,
 * keeping the bitmap at device-pixel size. DSI uses a single global OUT_XY
 * on both source-split mixers. DP has independent mixer-local origins. */
static inline A650_CURSOR_PLAN a650_cursor_plan(const A650_CURSOR_SHAPE *s, A650_CURSOR_POS pos,
    uint32_t sw, uint32_t sh, uint32_t pw, uint32_t ph, uint32_t rot, int stretch, int split_dp)
{
    A650_CURSOR_PLAN plan = {0};
    if (!pos.visible || !s->w || !s->h || !sw || !sh || !pw || !ph ||
        pw > 65535u || ph > 65535u || (split_dp && pw < 2)) return plan;

    A650_VIEWPORT v = a650_viewport_ex(sw, sh, pw, ph, rot, stretch);
    int64_t hx = s->hot_x, hy = s->hot_y;
    int64_t x = pos.x + hx, y = pos.y + hy;
    a650_cursor_rotate(&x, &y, sw, sh, rot);
    a650_cursor_rotate(&hx, &hy, s->w, s->h, rot);
    int swap = a650_rot_is_portrait(rot);
    x = v.x + a650_cursor_scale(x, swap ? sh : sw, v.w) - hx;
    y = v.y + a650_cursor_scale(y, swap ? sw : sh, v.h) - hy;
    int64_t end_x = x + (swap ? s->h : s->w), end_y = y + (swap ? s->w : s->h);
    if (end_x > v.x + v.w) end_x = v.x + v.w;
    if (end_y > v.y + v.h) end_y = v.y + v.h;
    int64_t top = y < v.y ? v.y : y;
    for (unsigned i = 0; i <= (unsigned)!!split_dp; ++i) {
        int64_t start = i ? pw / 2 : 0, limit = !i && split_dp ? pw / 2 : pw;
        int64_t left = x < v.x ? v.x : x;
        if (left < start) left = start;
        int64_t right = end_x > limit ? limit : end_x;
        if (left >= right || top >= end_y) continue;
        A650_CURSOR_SLICE *r = &plan.slice[i];
        r->sx = (uint32_t)(left - x);
        r->sy = (uint32_t)(top - y);
        r->dx = (uint32_t)(left - start);
        r->dy = (uint32_t)top;
        r->w = (uint32_t)(right - left);
        r->h = (uint32_t)(end_y - top);
        plan.mask |= 1u << i;
    }
    return plan;
}

/* A hide has no new DMA address, but the old buffer remains owned until
 * the LM and CTL routing has latched too. VIG/other DMA bits are independent. */
static inline uint32_t a650_cursor_pending_mask(int dp, int dual)
{
    return DPU9_MPO_FLUSH_CTL | (dp ?
        DPU9_MPO_FLUSH_DMA5 | (1u << 8) | (dual ? DPU9_MPO_FLUSH_DMA3 | (1u << 9) : 0u) :
        DPU9_MPO_FLUSH_DMA4 | DPU9_MPO_FLUSH_LM0 | DPU9_MPO_FLUSH_LM1);
}

/* Caller holds the target flip guard. A zero return defers the entire update
 * until the previous cursor and mixer writes latch. */
int a650_cursor_commit(const A650_MPO_HW_IO *io, int dp, int dual,
                       const A650_CURSOR_PLAN *plan, uint32_t old_mask, uint32_t pa);
