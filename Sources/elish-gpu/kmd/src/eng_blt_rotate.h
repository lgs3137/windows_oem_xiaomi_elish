/*
 * eng_blt_rotate.h - Portable WDDM Present rotation/rectangle mapping helpers.
 * Rotation values follow D3DKMDT_VPPR_*: 1=identity, 2=90 CCW,
 * 3=180, 4=270 CCW. The helpers intentionally contain no WDK types so the
 * exact coordinate rules can be validated by a host-side C harness.
 */
#ifndef A650_ENG_BLT_ROTATE_H
#define A650_ENG_BLT_ROTATE_H

#include <stdint.h>

#define A650_BLT_ROT_IDENTITY 1u
#define A650_BLT_ROT_90       2u
#define A650_BLT_ROT_180      3u
#define A650_BLT_ROT_270      4u

typedef struct _A650_BLT_RECT64 {
    int64_t left;
    int64_t top;
    int64_t right;
    int64_t bottom;
} A650_BLT_RECT64;

static inline int a650_blt_rot_is_quarter_turn(uint32_t rotation)
{
    return (rotation == A650_BLT_ROT_90 || rotation == A650_BLT_ROT_270) ? 1 : 0;
}

/* Convert physical allocation dimensions into the rotation-agnostic VidPN
 * coordinate space used by SrcRect, DstRect and pDstSubRects. */
static inline int a650_blt_logical_size(uint32_t rotation,
                                        uint32_t physical_width,
                                        uint32_t physical_height,
                                        uint32_t *logical_width,
                                        uint32_t *logical_height)
{
    if (logical_width == 0 || logical_height == 0 ||
        physical_width == 0 || physical_height == 0 ||
        rotation < A650_BLT_ROT_IDENTITY || rotation > A650_BLT_ROT_270) {
        return 0;
    }
    if (a650_blt_rot_is_quarter_turn(rotation)) {
        *logical_width = physical_height;
        *logical_height = physical_width;
    } else {
        *logical_width = physical_width;
        *logical_height = physical_height;
    }
    return 1;
}

static inline int a650_blt_rect_intersect(const A650_BLT_RECT64 *a,
                                           const A650_BLT_RECT64 *b,
                                           A650_BLT_RECT64 *out)
{
    if (a == 0 || b == 0 || out == 0) {
        return 0;
    }
    out->left = (a->left > b->left) ? a->left : b->left;
    out->top = (a->top > b->top) ? a->top : b->top;
    out->right = (a->right < b->right) ? a->right : b->right;
    out->bottom = (a->bottom < b->bottom) ? a->bottom : b->bottom;
    return (out->right > out->left && out->bottom > out->top) ? 1 : 0;
}

/* Map one logical VidPN pixel to the byte-addressed physical destination
 * coordinate. This matches the Microsoft KMDOD GetRowStart pitch rules. */
static inline int a650_blt_map_dst_pixel(uint32_t rotation,
                                          uint32_t physical_width,
                                          uint32_t physical_height,
                                          int64_t logical_x,
                                          int64_t logical_y,
                                          uint32_t *physical_x,
                                          uint32_t *physical_y)
{
    int64_t px, py;
    if (physical_width == 0 || physical_height == 0 ||
        physical_x == 0 || physical_y == 0 || logical_x < 0 || logical_y < 0) {
        return 0;
    }
    switch (rotation) {
    case A650_BLT_ROT_IDENTITY:
        px = logical_x;
        py = logical_y;
        break;
    case A650_BLT_ROT_90:
        /* logical width=physical height, logical height=physical width */
        px = logical_y;
        py = (int64_t)physical_height - 1 - logical_x;
        break;
    case A650_BLT_ROT_180:
        px = (int64_t)physical_width - 1 - logical_x;
        py = (int64_t)physical_height - 1 - logical_y;
        break;
    case A650_BLT_ROT_270:
        /* logical width=physical height, logical height=physical width */
        px = (int64_t)physical_width - 1 - logical_y;
        py = logical_x;
        break;
    default:
        return 0;
    }
    if (px < 0 || py < 0 || px >= physical_width || py >= physical_height) {
        return 0;
    }
    *physical_x = (uint32_t)px;
    *physical_y = (uint32_t)py;
    return 1;
}

/* Map one axis of a logical destination coordinate through the corresponding
 * source/destination rectangle ratio. Positive extents are at most 2^32-1
 * (RECT coordinates are LONG), so unsigned 64-bit multiplication is exact. */
static inline int a650_blt_map_src_axis(int64_t src_begin, int64_t src_end,
                                        int64_t dst_begin, int64_t dst_end,
                                        int64_t logical_pos, int64_t *source_pos)
{
    int64_t src_extent = src_end - src_begin;
    int64_t dst_extent = dst_end - dst_begin;
    int64_t relative = logical_pos - dst_begin;
    uint64_t scaled;
    if (source_pos == 0 || src_extent <= 0 || dst_extent <= 0 ||
        relative < 0 || relative >= dst_extent) {
        return 0;
    }
    scaled = ((uint64_t)relative * (uint64_t)src_extent) / (uint64_t)dst_extent;
    *source_pos = src_begin + (int64_t)scaled;
    return 1;
}

/* Map a logical destination pixel through the SrcRect/DstRect stretch ratio.
 * Callers validate the result against the actual allocation/pitch/size. */
static inline int a650_blt_map_src_pixel(const A650_BLT_RECT64 *src_rect,
                                          const A650_BLT_RECT64 *dst_rect,
                                          int64_t logical_x,
                                          int64_t logical_y,
                                          int64_t *source_x,
                                          int64_t *source_y)
{
    if (src_rect == 0 || dst_rect == 0 || source_x == 0 || source_y == 0) {
        return 0;
    }
    return a650_blt_map_src_axis(src_rect->left, src_rect->right,
                                 dst_rect->left, dst_rect->right,
                                 logical_x, source_x) &&
           a650_blt_map_src_axis(src_rect->top, src_rect->bottom,
                                 dst_rect->top, dst_rect->bottom,
                                 logical_y, source_y);
}

/* Map logical destination damage to its physical, axis-aligned bounding rect.
 * The input must already be clipped to the logical surface bounds. */
static inline int a650_blt_map_dirty_rect(uint32_t rotation,
                                           uint32_t physical_width,
                                           uint32_t physical_height,
                                           const A650_BLT_RECT64 *logical_rect,
                                           A650_BLT_RECT64 *physical_rect)
{
    if (logical_rect == 0 || physical_rect == 0 ||
        logical_rect->right <= logical_rect->left ||
        logical_rect->bottom <= logical_rect->top) {
        return 0;
    }
    switch (rotation) {
    case A650_BLT_ROT_IDENTITY:
        *physical_rect = *logical_rect;
        break;
    case A650_BLT_ROT_90:
        physical_rect->left = logical_rect->top;
        physical_rect->top = (int64_t)physical_height - logical_rect->right;
        physical_rect->right = logical_rect->bottom;
        physical_rect->bottom = (int64_t)physical_height - logical_rect->left;
        break;
    case A650_BLT_ROT_180:
        physical_rect->left = (int64_t)physical_width - logical_rect->right;
        physical_rect->top = (int64_t)physical_height - logical_rect->bottom;
        physical_rect->right = (int64_t)physical_width - logical_rect->left;
        physical_rect->bottom = (int64_t)physical_height - logical_rect->top;
        break;
    case A650_BLT_ROT_270:
        physical_rect->left = (int64_t)physical_width - logical_rect->bottom;
        physical_rect->top = logical_rect->left;
        physical_rect->right = (int64_t)physical_width - logical_rect->top;
        physical_rect->bottom = logical_rect->right;
        break;
    default:
        return 0;
    }
    return (physical_rect->left >= 0 && physical_rect->top >= 0 &&
            physical_rect->right <= physical_width &&
            physical_rect->bottom <= physical_height &&
            physical_rect->right > physical_rect->left &&
            physical_rect->bottom > physical_rect->top) ? 1 : 0;
}

#endif /* A650_ENG_BLT_ROTATE_H */
