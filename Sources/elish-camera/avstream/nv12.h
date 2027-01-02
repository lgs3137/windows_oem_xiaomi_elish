/* The ISP keeps bottom-up BGRX for temporal filtering. Emit top-down NV12
 * with a full Y plane followed by interleaved U,V pairs (BT.601 studio range).
 * Both dimensions are even. Round chroma once per four RGB pixels. */
#pragma once

static __forceinline UCHAR AvLuma(ULONG pixel)
{
    return (UCHAR)(16 + ((66 * ((pixel >> 16) & 255) +
                         129 * ((pixel >> 8) & 255) + 25 * (pixel & 255) + 128) >> 8));
}

static void AvPackNv12(const ULONG *src, UCHAR *dst, ULONG width, ULONG height)
{
    UCHAR *uv = dst + width * height;
    for (ULONG y = 0; y < height; y += 2) {
        const ULONG *top = src + (height - 1 - y) * width;
        const ULONG *bottom = top - width;
        for (ULONG x = 0; x < width; x += 2) {
            ULONG a = top[x], b = top[x+1], c = bottom[x], d = bottom[x+1];
            dst[x] = AvLuma(a);
            dst[x+1] = AvLuma(b);
            dst[width+x] = AvLuma(c);
            dst[width+x+1] = AvLuma(d);
            /* Sum R and B in separate 16-bit lanes. */
            ULONG rb = (a & 0xff00ff) + (b & 0xff00ff) + (c & 0xff00ff) + (d & 0xff00ff);
            LONG red = (LONG)(rb >> 16), blue = (LONG)(rb & 0xffff);
            LONG green = (LONG)(((a & 0xff00) + (b & 0xff00) + (c & 0xff00) + (d & 0xff00)) >> 8);
            uv[x] = (UCHAR)((128 * 1024 + 512 - 38 * red - 74 * green + 112 * blue) >> 10);
            uv[x+1] = (UCHAR)((128 * 1024 + 512 + 112 * red - 94 * green - 18 * blue) >> 10);
        }
        dst += 2 * width;
        uv += width;
    }
}
