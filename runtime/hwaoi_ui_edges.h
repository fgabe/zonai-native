// The 2D layer's panels are quads cut from texture sheets, 20 texels wide with a 2 texel gap between tiles. Above 1080p
// a pixel at a piece's edge samples within half a texel of the tile's border and blends the empty gap in: thin lines at
// the joins. Each edge inside the sheet moves in by half a texel; one on the sheet's border is clamped by the sampler.
#ifndef HWAOI_UI_EDGES_H
#define HWAOI_UI_EDGES_H
#include <stdint.h>
#include <string.h>

// One axis of a quad: the coordinates of its four vertices, size the sheet's texels along it.
static void hwaoi_ui_inset_axis(float c[4], uint32_t size) {
    float lo = c[0], hi = c[0], half = 0.5f / (float)size;
    for (int i = 1; i < 4; i++) lo = c[i] < lo ? c[i] : lo, hi = c[i] > hi ? c[i] : hi;
    if (!(hi - lo > 4 * half)) return;   // two texels or less (or a NaN): nothing would be left
    for (int i = 0; i < 4; i++) {
        if (c[i] == lo && lo > 0) c[i] += half;
        else if (c[i] == hi && hi < 1) c[i] -= half;
    }
}

// Insets the quads of a draw: indices 4k + {0 1 2 1 3 2}, v the vertices from index first on, uv the byte offset of their
// two texture coordinates. 0, with nothing changed, when the indices are not such quads.
static int hwaoi_ui_inset(const uint16_t *ix, uint32_t count, uint8_t *v, uint32_t first, uint32_t stride, uint32_t uv,
                          uint32_t w, uint32_t h) {
    static const uint8_t quad[6] = {0, 1, 2, 1, 3, 2};
    if (!count || count % 6 || !w || !h) return 0;
    for (uint32_t i = 0; i < count; i++)
        if (ix[i] != ix[i / 6 * 6] + quad[i % 6] || (i && i % 6 == 0 && ix[i] != ix[i - 6] + 4)) return 0;
    for (uint32_t q = 0; q < count; q += 6) {
        uint8_t *at = v + (size_t)(ix[q] - first) * stride + uv;
        for (int axis = 0; axis < 2; axis++) {
            float c[4];
            for (int i = 0; i < 4; i++) memcpy(&c[i], at + (size_t)i * stride + 4 * axis, 4);
            hwaoi_ui_inset_axis(c, axis ? h : w);
            for (int i = 0; i < 4; i++) memcpy(at + (size_t)i * stride + 4 * axis, &c[i], 4);
        }
    }
    return 1;
}
#endif
