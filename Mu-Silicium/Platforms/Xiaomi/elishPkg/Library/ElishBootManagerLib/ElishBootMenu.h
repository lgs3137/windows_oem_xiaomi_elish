// SPDX-License-Identifier: MIT
// ElishBootMenu.h — Portable, zero-float, zero-heap full-screen 32-bit GOP
// framebuffer renderer for elish (Xiaomi Pad 5 Pro / SM8250, 1600x2560 native).
//
// Features:
//   - Solid matte dark obsidian aesthetic (#0B0D12), ZERO gradients anywhere.
//   - Analytical Q24.8 fixed-point Signed Distance Field (SDF) rounded cards
//     with razor-crisp subpixel anti-aliased borders and left accent pill.
//   - Retina 8-bit anti-aliased Inter Display typography (ElishBootMenuFont.h):
//       * Pre-kerned Inter SemiBold title ("Xiaomi Pad 5 Pro")
//       * Full printable ASCII (0x20..0x7E) Inter Medium atlas + 654 FreeType
//         kerning pairs for rendering ANY dynamically discovered OS label with
//         exact optical cap-height centering and automatic "..." truncation.
//   - Exact 1:1 native fast path at 3048x2032 / 2032x3048 and 2D bilinear
//     scaling for any arbitrary resolution / aspect ratio.
//   - Supports 1..7 dynamic OS cards plus optional 3px bottom accent hairline
//     during the auto-boot countdown (vanishing immediately on keypress).
//   - Full-screen pure-black framebuffer clear (0x00000000) across entire Stride*Height.
#ifndef ELISH_BOOT_MENU_H
#define ELISH_BOOT_MENU_H

#include "ElishBootMenuFont.h"
#include "ElishBootMenuChinese.h"

#define ELISH_MENU_ITEM_COUNT  2u  /* Legacy default count */
#define ELISH_MENU_MAX_ITEMS   7u  /* Dynamic multi-OS capacity (1..7 cards) */
#define ELISH_MENU_LABEL_MAX   48u /* Null-terminated ASCII display label buffer */
#define ELISH_MENU_REF_HEIGHT  2032u

/* Exact solid matte dark palette (0x00RRGGBB) — ZERO gradients */
#define ELISH_COL_CANVAS       0x0B0D12u
#define ELISH_COL_TITLE        0xF4F7FBu
#define ELISH_COL_CARD_SEL_BG  0x1A202Cu
#define ELISH_COL_CARD_SEL_BD  0x4D8DFFu
#define ELISH_COL_CARD_SEL_TX  0xF4F7FBu
#define ELISH_COL_CARD_UNS_BG  0x12151Cu
#define ELISH_COL_CARD_UNS_BD  0x232936u
#define ELISH_COL_CARD_UNS_TX  0x8A94A6u
#define ELISH_COL_ACCENT       0x4D8DFFu

typedef enum {
  ElishPixelBgrx = 0, /* EFI PixelBlueGreenRedReserved8BitPerColor: LE 0x00RRGGBB */
  ElishPixelRgbx = 1  /* EFI PixelRedGreenBlueReserved8BitPerColor: LE 0x00BBGGRR */
} ELISH_PIXEL_FORMAT;

typedef struct {
  elish_u32         *Pixels;
  elish_u32          Width;
  elish_u32          Height;
  elish_u32          Stride; /* PixelsPerScanLine (>= Width) */
  ELISH_PIXEL_FORMAT Format;
} ELISH_FB;

typedef struct {
  elish_i32 X;
  elish_i32 Y;
  elish_i32 W;
  elish_i32 H;
} ELISH_RECT;

typedef struct {
  elish_u32  ScaleNum;
  elish_u32  ScaleDen;
  elish_u32  ItemCount;
  char        Labels[ELISH_MENU_MAX_ITEMS][ELISH_MENU_LABEL_MAX];
  ELISH_RECT TitleRect;
  ELISH_RECT CardRect[ELISH_MENU_MAX_ITEMS];
  ELISH_RECT CardsBounds;
  elish_i32  CardRadius256;
  elish_i32  BorderWidth256;
  elish_i32  PillInsetX;
  elish_i32  PillWidth;
  elish_i32  PillHeight;
  elish_i32  TextInsetX;
  elish_i32  TextRightPad;
  elish_i32  HairlineHeight;
} ELISH_MENU_LAYOUT;

static inline void
ElishCopyLabel (char *Dst, elish_u32 DstCap, const char *Src)
{
  if (Dst == NULL || DstCap == 0u) {
    return;
  }
  elish_u32 i = 0u;
  // Only these exact fixed UTF-8 labels have embedded Chinese glyphs.
  if (Src != NULL && ElishChineseLabel (Src) != NULL) {
    while (Src[i] && i + 1u < DstCap) { Dst[i] = Src[i]; i++; }
    Dst[i] = '\0';
    return;
  }
  if (Src != NULL) {
    while (Src[i] != '\0' && i + 1u < DstCap) {
      elish_u8 Ch = (elish_u8)Src[i];
      Dst[i] = (Ch >= ELISH_FONT_ASCII_FIRST && Ch <= ELISH_FONT_ASCII_LAST) ? (char)Ch : ' ';
      i++;
    }
  }
  Dst[i] = '\0';
}

static inline elish_u32
ElishPackRgb (ELISH_PIXEL_FORMAT Fmt, elish_u8 R, elish_u8 G, elish_u8 B)
{
  if (Fmt == ElishPixelRgbx) {
    return ((elish_u32)B << 16) | ((elish_u32)G << 8) | (elish_u32)R;
  }
  return ((elish_u32)R << 16) | ((elish_u32)G << 8) | (elish_u32)B;
}

static inline elish_u32
ElishPackHex (ELISH_PIXEL_FORMAT Fmt, elish_u32 RgbHex)
{
  elish_u8 R = (elish_u8)((RgbHex >> 16) & 0xFFu);
  elish_u8 G = (elish_u8)((RgbHex >> 8) & 0xFFu);
  elish_u8 B = (elish_u8)(RgbHex & 0xFFu);
  return ElishPackRgb (Fmt, R, G, B);
}

static inline void
ElishUnpackPixel (ELISH_PIXEL_FORMAT Fmt, elish_u32 Px, elish_u8 *R, elish_u8 *G, elish_u8 *B)
{
  if (Fmt == ElishPixelRgbx) {
    *R = (elish_u8)(Px & 0xFFu);
    *G = (elish_u8)((Px >> 8) & 0xFFu);
    *B = (elish_u8)((Px >> 16) & 0xFFu);
  } else {
    *R = (elish_u8)((Px >> 16) & 0xFFu);
    *G = (elish_u8)((Px >> 8) & 0xFFu);
    *B = (elish_u8)(Px & 0xFFu);
  }
}

static inline elish_u32
ElishBlendRgb (ELISH_PIXEL_FORMAT Fmt, elish_u32 BgPx, elish_u32 FgHex, elish_u32 Alpha255)
{
  if (Alpha255 == 0u) {
    return BgPx;
  }
  if (Alpha255 >= 255u) {
    return ElishPackHex (Fmt, FgHex);
  }
  elish_u8 Br, Bg, Bb;
  ElishUnpackPixel (Fmt, BgPx, &Br, &Bg, &Bb);
  elish_u32 Fr = (FgHex >> 16) & 0xFFu;
  elish_u32 Fg = (FgHex >> 8) & 0xFFu;
  elish_u32 Fb = FgHex & 0xFFu;
  elish_u32 Inv = 255u - Alpha255;
  elish_u8 Or = (elish_u8)((Fr * Alpha255 + (elish_u32)Br * Inv + 127u) / 255u);
  elish_u8 Og = (elish_u8)((Fg * Alpha255 + (elish_u32)Bg * Inv + 127u) / 255u);
  elish_u8 Ob = (elish_u8)((Fb * Alpha255 + (elish_u32)Bb * Inv + 127u) / 255u);
  return ElishPackRgb (Fmt, Or, Og, Ob);
}

/* Exact integer floor square root for 64-bit unsigned values (zero float deps). */
static inline elish_u64
ElishISqrt64 (elish_u64 N)
{
  elish_u64 Res = 0u;
  elish_u64 Bit = 1ULL << 62;
  while (Bit > N) {
    Bit >>= 2;
  }
  while (Bit != 0u) {
    if (N >= Res + Bit) {
      N -= Res + Bit;
      Res = (Res >> 1) + Bit;
    } else {
      Res >>= 1;
    }
    Bit >>= 2;
  }
  return Res;
}

static inline elish_i32
ElishScaleI32 (elish_i32 Val, elish_u32 Num, elish_u32 Den)
{
  if (Num == Den) {
    return Val;
  }
  elish_i64 Prod = (elish_i64)Val * (elish_i64)Num;
  if (Prod >= 0) {
    return (elish_i32)((Prod + (elish_i64)(Den / 2u)) / (elish_i64)Den);
  }
  return (elish_i32)((Prod - (elish_i64)(Den / 2u)) / (elish_i64)Den);
}

static inline elish_i32
ElishClampCov255 (elish_i64 Dist256)
{
  /* Smooth 1-pixel anti-aliasing ramp over [-128, +128] in Q24.8 subpixel units. */
  elish_i64 Cov = 128 - Dist256;
  if (Cov <= 0) {
    return 0;
  }
  if (Cov >= 256) {
    return 255;
  }
  return (elish_i32)((Cov * 255 + 128) >> 8);
}

/* Exact analytical rounded-rectangle signed distance at pixel center (Px, Py),
 * returned in Q24.8 units (256 = 1.0 pixel; negative inside, positive outside). */
static inline elish_i64
ElishRoundedRectSdf256 (
  elish_i32 Px,
  elish_i32 Py,
  elish_i64 Cx256,
  elish_i64 Cy256,
  elish_i64 Hx256,
  elish_i64 Hy256,
  elish_i64 R256
  )
{
  elish_i64 X256 = ((elish_i64)Px << 8) + 128;
  elish_i64 Y256 = ((elish_i64)Py << 8) + 128;
  elish_i64 Dx = X256 - Cx256;
  elish_i64 Dy = Y256 - Cy256;
  if (Dx < 0) { Dx = -Dx; }
  if (Dy < 0) { Dy = -Dy; }

  elish_i64 Qx = Dx - (Hx256 - R256);
  elish_i64 Qy = Dy - (Hy256 - R256);
  if (Qx > 0 && Qy > 0) {
    elish_u64 Sq = (elish_u64)Qx * (elish_u64)Qx + (elish_u64)Qy * (elish_u64)Qy;
    return (elish_i64)ElishISqrt64 (Sq) - R256;
  }
  return ((Qx > Qy) ? Qx : Qy) - R256;
}

#define ELISH_MENU_TITLE "Xiaomi Pad 5 Pro"
static inline elish_i32 ElishMeasureAscii256 (const char *Text, elish_u32 Len);

static inline void
ElishComputeLayoutDynamic (
  elish_u32        Width,
  elish_u32        Height,
  elish_u32        ItemCount,
  const char *const *Labels,
  ELISH_MENU_LAYOUT *Out
  )
{
  if (ItemCount == 0u) {
    ItemCount = 1u;
  }
  if (ItemCount > ELISH_MENU_MAX_ITEMS) {
    ItemCount = ELISH_MENU_MAX_ITEMS;
  }
  Out->ItemCount = ItemCount;
  for (elish_u32 i = 0u; i < ELISH_MENU_MAX_ITEMS; i++) {
    if (Labels != NULL && i < ItemCount && Labels[i] != NULL && Labels[i][0] != '\0') {
      ElishCopyLabel (Out->Labels[i], ELISH_MENU_LABEL_MAX, Labels[i]);
    } else {
      Out->Labels[i][0] = '\0';
    }
    Out->CardRect[i].X = 0;
    Out->CardRect[i].Y = 0;
    Out->CardRect[i].W = 0;
    Out->CardRect[i].H = 0;
  }

  elish_u32 MinDim = (Width < Height) ? Width : Height;
  elish_u32 ScaleNum = MinDim;
  elish_u32 ScaleDen = ELISH_MENU_REF_HEIGHT;

  elish_u32 RefTitleW = (elish_u32)(((elish_i64)ElishMeasureAscii256 (
                          ELISH_MENU_TITLE, sizeof (ELISH_MENU_TITLE) - 1u) * 52) / (29 * 256));
  elish_u32 RefTitleH = (ELISH_FONT_ITEM_CAP_H * 52u) / 29u;
  elish_u32 RefCardW = 860u;
  elish_u32 RefMaxW  = (RefTitleW > RefCardW)
                          ? RefTitleW
                          : RefCardW;

  /* Guarantee title and cards always fit with generous horizontal margins. */
  if (Width > 0u && RefMaxW > 0u) {
    elish_u64 MaxScaleNum = ((elish_u64)Width * 84u * ScaleDen) / (100u * (elish_u64)RefMaxW);
    if (MaxScaleNum < (elish_u64)ScaleNum) {
      ScaleNum = (elish_u32)MaxScaleNum;
    }
  }
  /* Guarantee vertical fit across 1..7 stacked cards on any aspect ratio. */
  elish_u32 RefTitleGap = (ItemCount >= 5u) ? 60u : ((ItemCount >= 4u) ? 76u : 96u);
  elish_u32 RefCardH    = (ItemCount >= 5u) ? 114u : ((ItemCount >= 4u) ? 128u : 138u);
  elish_u32 RefCardGap  = (ItemCount >= 5u) ? 20u : ((ItemCount >= 4u) ? 24u : 28u);
  elish_u32 RefTotalH   = RefTitleH + RefTitleGap
                         + ItemCount * RefCardH + (ItemCount - 1u) * RefCardGap;
  if (Height > 0u && RefTotalH > 0u) {
    elish_u64 MaxScaleV = ((elish_u64)Height * 82u * ScaleDen) / (100u * (elish_u64)RefTotalH);
    if (MaxScaleV < (elish_u64)ScaleNum) {
      ScaleNum = (elish_u32)MaxScaleV;
    }
  }
  if (ScaleNum < 256u) {
    ScaleNum = 256u;
  }

  Out->ScaleNum = ScaleNum;
  Out->ScaleDen = ScaleDen;

  elish_i32 TitleW   = ElishScaleI32 ((elish_i32)RefTitleW,  ScaleNum, ScaleDen);
  elish_i32 TitleH   = ElishScaleI32 ((elish_i32)RefTitleH, ScaleNum, ScaleDen);
  elish_i32 TitleGap = ElishScaleI32 ((elish_i32)RefTitleGap, ScaleNum, ScaleDen);
  elish_i32 CardW    = ElishScaleI32 ((elish_i32)RefCardW, ScaleNum, ScaleDen);
  elish_i32 CardH    = ElishScaleI32 ((elish_i32)RefCardH, ScaleNum, ScaleDen);
  elish_i32 CardGap  = ElishScaleI32 ((elish_i32)RefCardGap, ScaleNum, ScaleDen);

  if (TitleW < 1)  { TitleW = 1; }
  if (TitleH < 1)  { TitleH = 1; }
  if (CardW < 64)  { CardW = 64; }
  if (CardH < 24)  { CardH = 24; }
  if (CardGap < 4) { CardGap = 4; }

  elish_i32 CardsH = (elish_i32)ItemCount * CardH + (elish_i32)(ItemCount - 1u) * CardGap;
  elish_i32 TotalH = TitleH + TitleGap + CardsH;
  /* Subtle upward optical centering (~1.2% of reference height) so visual weight sits calmly centered. */
  elish_i32 OpticalNudge = ElishScaleI32 (24, ScaleNum, ScaleDen);
  elish_i32 TopY = ((elish_i32)Height - TotalH) / 2 - OpticalNudge;
  if (TopY < 16) {
    TopY = ((elish_i32)Height - TotalH) / 2;
    if (TopY < 0) { TopY = 0; }
  }

  Out->TitleRect.X = ((elish_i32)Width - TitleW) / 2;
  Out->TitleRect.Y = TopY;
  Out->TitleRect.W = TitleW;
  Out->TitleRect.H = TitleH;

  elish_i32 CardX  = ((elish_i32)Width - CardW) / 2;
  elish_i32 Card0Y = TopY + TitleH + TitleGap;

  for (elish_u32 i = 0u; i < ItemCount; i++) {
    Out->CardRect[i].X = CardX;
    Out->CardRect[i].Y = Card0Y + (elish_i32)i * (CardH + CardGap);
    Out->CardRect[i].W = CardW;
    Out->CardRect[i].H = CardH;
  }

  Out->CardsBounds.X = CardX - 4;
  Out->CardsBounds.Y = Card0Y - 4;
  Out->CardsBounds.W = CardW + 8;
  Out->CardsBounds.H = CardsH + 8;

  Out->CardRadius256  = ElishScaleI32 (22 * 256, ScaleNum, ScaleDen);
  Out->BorderWidth256 = ElishScaleI32 (2 * 256,  ScaleNum, ScaleDen);
  if (Out->BorderWidth256 < 320) {
    Out->BorderWidth256 = 320; /* Minimum 1.25px crisp border on low-res screens */
  }
  Out->PillInsetX = ElishScaleI32 (30, ScaleNum, ScaleDen);
  Out->PillWidth  = ElishScaleI32 (7,  ScaleNum, ScaleDen);
  Out->PillHeight = ElishScaleI32 ((ItemCount >= 5u) ? 48 : 56, ScaleNum, ScaleDen);
  if (Out->PillWidth < 3)   { Out->PillWidth = 3; }
  if (Out->PillHeight < 12) { Out->PillHeight = 12; }

  Out->TextInsetX     = ElishScaleI32 (72, ScaleNum, ScaleDen);
  Out->TextRightPad   = ElishScaleI32 (44, ScaleNum, ScaleDen);
  Out->HairlineHeight = ElishScaleI32 (3,  ScaleNum, ScaleDen);
  if (Out->HairlineHeight < 2) { Out->HairlineHeight = 2; }
}

static inline void
ElishComputeLayout (elish_u32 Width, elish_u32 Height, ELISH_MENU_LAYOUT *Out)
{
  static const char *const DefaultLabels[2] = { "Windows 11", "Switch Slot" };
  ElishComputeLayoutDynamic (Width, Height, 2u, DefaultLabels, Out);
}

/* Fill a clipped rectangle with a solid color. */
static inline void
ElishFillRectSolid (const ELISH_FB *Fb, elish_i32 X, elish_i32 Y, elish_i32 W, elish_i32 H, elish_u32 RgbHex)
{
  if (Fb == NULL || Fb->Pixels == NULL || W <= 0 || H <= 0) {
    return;
  }
  elish_i32 X0 = (X < 0) ? 0 : X;
  elish_i32 Y0 = (Y < 0) ? 0 : Y;
  elish_i32 X1 = X + W;
  elish_i32 Y1 = Y + H;
  if (X1 > (elish_i32)Fb->Width)  { X1 = (elish_i32)Fb->Width; }
  if (Y1 > (elish_i32)Fb->Height) { Y1 = (elish_i32)Fb->Height; }
  if (X0 >= X1 || Y0 >= Y1) {
    return;
  }
  elish_u32 Px = ElishPackHex (Fb->Format, RgbHex);
  for (elish_i32 Py = Y0; Py < Y1; Py++) {
    elish_u32 *Row = Fb->Pixels + (elish_usize)Py * (elish_usize)Fb->Stride;
    for (elish_i32 P = X0; P < X1; P++) {
      Row[P] = Px;
    }
  }
}

/* Decode a single scanline of a PackBits RLE stream into OutRow[0..Width-1]. */
static inline void
ElishDecodeRleStream (
  const elish_u8 *Data,
  elish_u32       DataSize,
  elish_u32       RowOffset,
  elish_u32       Width,
  elish_u8       *OutRow
  )
{
  for (elish_u32 i = 0u; i < Width; i++) {
    OutRow[i] = 0u;
  }
  elish_u32 Pos = RowOffset;
  elish_u32 X = 0u;
  while (X < Width && Pos < DataSize) {
    elish_u8 Ctrl = Data[Pos++];
    if ((Ctrl & 0x80u) != 0u) {
      elish_u32 Cnt = (elish_u32)(Ctrl & 0x7Fu) + 1u;
      if (Pos >= DataSize) {
        break;
      }
      elish_u8 Val = Data[Pos++];
      if (X + Cnt > Width) {
        Cnt = Width - X;
      }
      for (elish_u32 k = 0u; k < Cnt; k++) {
        OutRow[X++] = Val;
      }
    } else {
      elish_u32 Cnt = (elish_u32)Ctrl + 1u;
      if (Pos + Cnt > DataSize) {
        Cnt = DataSize - Pos;
      }
      if (X + Cnt > Width) {
        Cnt = Width - X;
      }
      for (elish_u32 k = 0u; k < Cnt; k++) {
        OutRow[X++] = Data[Pos++];
      }
    }
  }
}

static inline void
ElishDecodeRleRow (const ELISH_GLYPH_RUN *Glyph, elish_u32 RowIdx, elish_u8 *OutRow)
{
  if (RowIdx >= Glyph->Height) {
    for (elish_u32 i = 0u; i < Glyph->Width; i++) { OutRow[i] = 0u; }
    return;
  }
  ElishDecodeRleStream (Glyph->Data, Glyph->DataSize, Glyph->RowOffsets[RowIdx], Glyph->Width, OutRow);
}

/* Composite an anti-aliased glyph run onto the framebuffer (used for pre-kerned title). */
static inline void
ElishDrawGlyphRun (
  const ELISH_FB        *Fb,
  const ELISH_GLYPH_RUN *Glyph,
  elish_i32              DstX,
  elish_i32              DstY,
  elish_u32              ScaleNum,
  elish_u32              ScaleDen,
  elish_u32              FgHex
  )
{
  if (Fb == NULL || Fb->Pixels == NULL || Glyph == NULL || Glyph->Width == 0u || Glyph->Height == 0u) {
    return;
  }
  if (Glyph->Width > ELISH_FONT_MAX_RUN_WIDTH) {
    return;
  }

  /* Fast 1:1 native path (exact zero-blur rasterized Inter Display at 3048x2032 / 2032x3048) */
  if (ScaleNum == ScaleDen) {
    elish_u8 RowBuf[ELISH_FONT_MAX_RUN_WIDTH];
    elish_i32 Sw = (elish_i32)Glyph->Width;
    elish_i32 Sh = (elish_i32)Glyph->Height;
    elish_i32 Y0 = (DstY < 0) ? -DstY : 0;
    elish_i32 Y1 = Sh;
    if (DstY + Y1 > (elish_i32)Fb->Height) { Y1 = (elish_i32)Fb->Height - DstY; }
    elish_i32 X0 = (DstX < 0) ? -DstX : 0;
    elish_i32 X1 = Sw;
    if (DstX + X1 > (elish_i32)Fb->Width) { X1 = (elish_i32)Fb->Width - DstX; }
    if (X0 >= X1 || Y0 >= Y1) {
      return;
    }

    for (elish_i32 Sy = Y0; Sy < Y1; Sy++) {
      ElishDecodeRleRow (Glyph, (elish_u32)Sy, RowBuf);
      elish_u32 *DstRow = Fb->Pixels + (elish_usize)(DstY + Sy) * (elish_usize)Fb->Stride + DstX;
      for (elish_i32 Sx = X0; Sx < X1; Sx++) {
        elish_u8 A = RowBuf[Sx];
        if (A != 0u) {
          DstRow[Sx] = ElishBlendRgb (Fb->Format, DstRow[Sx], FgHex, (elish_u32)A);
        }
      }
    }
    return;
  }

  /* Scaled bilinear path for arbitrary resolutions (e.g. 1920x1080, 1280x720) */
  elish_i32 DstW = ElishScaleI32 ((elish_i32)Glyph->Width,  ScaleNum, ScaleDen);
  elish_i32 DstH = ElishScaleI32 ((elish_i32)Glyph->Height, ScaleNum, ScaleDen);
  if (DstW <= 0 || DstH <= 0) {
    return;
  }
  elish_u8 Row0[ELISH_FONT_MAX_RUN_WIDTH];
  elish_u8 Row1[ELISH_FONT_MAX_RUN_WIDTH];
  elish_u32 Cached0 = 0xFFFFFFFFu;
  elish_u32 Cached1 = 0xFFFFFFFFu;

  elish_i32 Dy0 = (DstY < 0) ? -DstY : 0;
  elish_i32 Dy1 = DstH;
  if (DstY + Dy1 > (elish_i32)Fb->Height) { Dy1 = (elish_i32)Fb->Height - DstY; }
  elish_i32 Dx0 = (DstX < 0) ? -DstX : 0;
  elish_i32 Dx1 = DstW;
  if (DstX + Dx1 > (elish_i32)Fb->Width) { Dx1 = (elish_i32)Fb->Width - DstX; }
  if (Dx0 >= Dx1 || Dy0 >= Dy1) {
    return;
  }

  elish_u32 SrcW = Glyph->Width;
  elish_u32 SrcH = Glyph->Height;
  for (elish_i32 Dy = Dy0; Dy < Dy1; Dy++) {
    elish_i64 Sy256 = ((((elish_i64)Dy * 2 + 1) * (elish_i64)SrcH * 128) / (elish_i64)DstH) - 128;
    if (Sy256 < 0) { Sy256 = 0; }
    elish_u32 Sy0 = (elish_u32)(Sy256 >> 8);
    if (Sy0 >= SrcH) { Sy0 = SrcH - 1u; }
    elish_u32 Sy1 = (Sy0 + 1u < SrcH) ? (Sy0 + 1u) : (SrcH - 1u);
    elish_u32 Fy = (elish_u32)(Sy256 & 0xFF);

    if (Cached0 != Sy0) {
      ElishDecodeRleRow (Glyph, Sy0, Row0);
      Cached0 = Sy0;
    }
    if (Cached1 != Sy1) {
      if (Sy1 == Sy0) {
        for (elish_u32 i = 0u; i < SrcW; i++) { Row1[i] = Row0[i]; }
      } else {
        ElishDecodeRleRow (Glyph, Sy1, Row1);
      }
      Cached1 = Sy1;
    }

    elish_u32 *DstRow = Fb->Pixels + (elish_usize)(DstY + Dy) * (elish_usize)Fb->Stride + DstX;
    for (elish_i32 Dx = Dx0; Dx < Dx1; Dx++) {
      elish_i64 Sx256 = ((((elish_i64)Dx * 2 + 1) * (elish_i64)SrcW * 128) / (elish_i64)DstW) - 128;
      if (Sx256 < 0) { Sx256 = 0; }
      elish_u32 Sx0 = (elish_u32)(Sx256 >> 8);
      if (Sx0 >= SrcW) { Sx0 = SrcW - 1u; }
      elish_u32 Sx1 = (Sx0 + 1u < SrcW) ? (Sx0 + 1u) : (SrcW - 1u);
      elish_u32 Fx = (elish_u32)(Sx256 & 0xFF);

      elish_u32 A00 = Row0[Sx0];
      elish_u32 A10 = Row0[Sx1];
      elish_u32 A01 = Row1[Sx0];
      elish_u32 A11 = Row1[Sx1];
      elish_u32 Top = A00 * (256u - Fx) + A10 * Fx;
      elish_u32 Bot = A01 * (256u - Fx) + A11 * Fx;
      elish_u32 A   = (Top * (256u - Fy) + Bot * Fy + 32768u) >> 16;
      if (A != 0u) {
        if (A > 255u) { A = 255u; }
        DstRow[Dx] = ElishBlendRgb (Fb->Format, DstRow[Dx], FgHex, A);
      }
    }
  }
}

/* Binary search Inter kerning pair table (Q8.8 pixels). */
static inline elish_i32
ElishLookupKern256 (elish_u8 Left, elish_u8 Right)
{
  if (ELISH_FONT_KERN_COUNT == 0u) {
    return 0;
  }
  elish_u16 Key = (elish_u16)(((elish_u16)Left << 8) | (elish_u16)Right);
  elish_u32 Lo = 0u;
  elish_u32 Hi = ELISH_FONT_KERN_COUNT;
  while (Lo < Hi) {
    elish_u32 Mid = Lo + ((Hi - Lo) >> 1);
    elish_u16 Val = gElishItemKerns[Mid].Pair;
    if (Val == Key) {
      return (elish_i32)gElishItemKerns[Mid].Kern256;
    }
    if (Val < Key) {
      Lo = Mid + 1u;
    } else {
      Hi = Mid;
    }
  }
  return 0;
}

static inline const ELISH_ASCII_GLYPH *
ElishAsciiGlyph (elish_u8 Ch)
{
  if (Ch < ELISH_FONT_ASCII_FIRST || Ch > ELISH_FONT_ASCII_LAST) {
    Ch = (elish_u8)'?';
  }
  return &gElishItemGlyphs[Ch - ELISH_FONT_ASCII_FIRST];
}

/* Composite one Inter ASCII glyph at (DstX, DstY) using exact 1:1 native or bilinear scaling. */
static inline void
ElishDrawAsciiGlyph (
  const ELISH_FB          *Fb,
  const ELISH_ASCII_GLYPH *G,
  elish_i32                DstX,
  elish_i32                DstY,
  elish_u32                ScaleNum,
  elish_u32                ScaleDen,
  elish_u32                FgHex
  )
{
  if (G == NULL || G->Width == 0u || G->Height == 0u || G->Width > ELISH_FONT_MAX_GLYPH_W) {
    return;
  }
  const elish_u8  *Data    = gElishItemRleData + G->DataOffset;
  const elish_u32 *RowOffs = gElishItemRowOffsets + G->RowOffIdx;

  if (ScaleNum == ScaleDen) {
    elish_u8 RowBuf[ELISH_FONT_MAX_GLYPH_W];
    elish_i32 Sw = (elish_i32)G->Width;
    elish_i32 Sh = (elish_i32)G->Height;
    elish_i32 Y0 = (DstY < 0) ? -DstY : 0;
    elish_i32 Y1 = Sh;
    if (DstY + Y1 > (elish_i32)Fb->Height) { Y1 = (elish_i32)Fb->Height - DstY; }
    elish_i32 X0 = (DstX < 0) ? -DstX : 0;
    elish_i32 X1 = Sw;
    if (DstX + X1 > (elish_i32)Fb->Width) { X1 = (elish_i32)Fb->Width - DstX; }
    if (X0 >= X1 || Y0 >= Y1) {
      return;
    }
    for (elish_i32 Sy = Y0; Sy < Y1; Sy++) {
      ElishDecodeRleStream (Data, G->DataSize, RowOffs[Sy], G->Width, RowBuf);
      elish_u32 *DstRow = Fb->Pixels + (elish_usize)(DstY + Sy) * (elish_usize)Fb->Stride + DstX;
      for (elish_i32 Sx = X0; Sx < X1; Sx++) {
        elish_u8 A = RowBuf[Sx];
        if (A != 0u) {
          DstRow[Sx] = ElishBlendRgb (Fb->Format, DstRow[Sx], FgHex, (elish_u32)A);
        }
      }
    }
    return;
  }

  elish_i32 DstW = ElishScaleI32 ((elish_i32)G->Width,  ScaleNum, ScaleDen);
  elish_i32 DstH = ElishScaleI32 ((elish_i32)G->Height, ScaleNum, ScaleDen);
  if (DstW <= 0 || DstH <= 0) {
    return;
  }
  elish_u8 Row0[ELISH_FONT_MAX_GLYPH_W];
  elish_u8 Row1[ELISH_FONT_MAX_GLYPH_W];
  elish_u32 Cached0 = 0xFFFFFFFFu;
  elish_u32 Cached1 = 0xFFFFFFFFu;

  elish_i32 Dy0 = (DstY < 0) ? -DstY : 0;
  elish_i32 Dy1 = DstH;
  if (DstY + Dy1 > (elish_i32)Fb->Height) { Dy1 = (elish_i32)Fb->Height - DstY; }
  elish_i32 Dx0 = (DstX < 0) ? -DstX : 0;
  elish_i32 Dx1 = DstW;
  if (DstX + Dx1 > (elish_i32)Fb->Width) { Dx1 = (elish_i32)Fb->Width - DstX; }
  if (Dx0 >= Dx1 || Dy0 >= Dy1) {
    return;
  }

  elish_u32 SrcW = G->Width;
  elish_u32 SrcH = G->Height;
  for (elish_i32 Dy = Dy0; Dy < Dy1; Dy++) {
    elish_i64 Sy256 = ((((elish_i64)Dy * 2 + 1) * (elish_i64)SrcH * 128) / (elish_i64)DstH) - 128;
    if (Sy256 < 0) { Sy256 = 0; }
    elish_u32 Sy0 = (elish_u32)(Sy256 >> 8);
    if (Sy0 >= SrcH) { Sy0 = SrcH - 1u; }
    elish_u32 Sy1 = (Sy0 + 1u < SrcH) ? (Sy0 + 1u) : (SrcH - 1u);
    elish_u32 Fy = (elish_u32)(Sy256 & 0xFF);

    if (Cached0 != Sy0) {
      ElishDecodeRleStream (Data, G->DataSize, RowOffs[Sy0], SrcW, Row0);
      Cached0 = Sy0;
    }
    if (Cached1 != Sy1) {
      if (Sy1 == Sy0) {
        for (elish_u32 i = 0u; i < SrcW; i++) { Row1[i] = Row0[i]; }
      } else {
        ElishDecodeRleStream (Data, G->DataSize, RowOffs[Sy1], SrcW, Row1);
      }
      Cached1 = Sy1;
    }

    elish_u32 *DstRow = Fb->Pixels + (elish_usize)(DstY + Dy) * (elish_usize)Fb->Stride + DstX;
    for (elish_i32 Dx = Dx0; Dx < Dx1; Dx++) {
      elish_i64 Sx256 = ((((elish_i64)Dx * 2 + 1) * (elish_i64)SrcW * 128) / (elish_i64)DstW) - 128;
      if (Sx256 < 0) { Sx256 = 0; }
      elish_u32 Sx0 = (elish_u32)(Sx256 >> 8);
      if (Sx0 >= SrcW) { Sx0 = SrcW - 1u; }
      elish_u32 Sx1 = (Sx0 + 1u < SrcW) ? (Sx0 + 1u) : (SrcW - 1u);
      elish_u32 Fx = (elish_u32)(Sx256 & 0xFF);

      elish_u32 A00 = Row0[Sx0];
      elish_u32 A10 = Row0[Sx1];
      elish_u32 A01 = Row1[Sx0];
      elish_u32 A11 = Row1[Sx1];
      elish_u32 Top = A00 * (256u - Fx) + A10 * Fx;
      elish_u32 Bot = A01 * (256u - Fx) + A11 * Fx;
      elish_u32 A   = (Top * (256u - Fy) + Bot * Fy + 32768u) >> 16;
      if (A != 0u) {
        if (A > 255u) { A = 255u; }
        DstRow[Dx] = ElishBlendRgb (Fb->Format, DstRow[Dx], FgHex, A);
      }
    }
  }
}

/* Measure unscaled Inter ASCII string advance width in Q8.8 fixed-point pixels. */
static inline elish_i32
ElishMeasureAscii256 (const char *Text, elish_u32 Len)
{
  elish_i32 Total256 = 0;
  elish_u8 Prev = 0u;
  for (elish_u32 i = 0u; i < Len && Text[i] != '\0'; i++) {
    elish_u8 Ch = (elish_u8)Text[i];
    if (Ch < ELISH_FONT_ASCII_FIRST || Ch > ELISH_FONT_ASCII_LAST) {
      Ch = (elish_u8)'?';
    }
    if (Prev != 0u) {
      Total256 += ElishLookupKern256 (Prev, Ch);
    }
    Total256 += (elish_i32)ElishAsciiGlyph (Ch)->Advance256;
    Prev = Ch;
  }
  return Total256;
}

/* Draw any dynamic ASCII string in Inter Medium, optically centered on CenterY,
 * with native FreeType kerning and automatic "..." ellipsis truncation if > MaxW. */
static inline void
ElishDrawAsciiString (
  const ELISH_FB *Fb,
  const char      *Text,
  elish_i32       DstX,
  elish_i32       CenterY,
  elish_i32       MaxW,
  elish_u32       ScaleNum,
  elish_u32       ScaleDen,
  elish_u32       FgHex
  )
{
  if (Fb == NULL || Fb->Pixels == NULL || Text == NULL || Text[0] == '\0' || MaxW <= 0) {
    return;
  }

  const ELISH_GLYPH_RUN *Chinese = ElishChineseLabel (Text);
  if (Chinese != NULL) {
    // Shrink a whole fixed label if necessary; never truncate a UTF-8 sequence.
    if (ElishScaleI32 (Chinese->Width, ScaleNum, ScaleDen) > MaxW) {
      ScaleNum = (elish_u32)(((elish_u64)MaxW * ScaleDen) / Chinese->Width);
    }
    ElishDrawGlyphRun (Fb, Chinese, DstX,
      CenterY - ElishScaleI32 (Chinese->Height, ScaleNum, ScaleDen) / 2,
      ScaleNum, ScaleDen, FgHex);
    return;
  }

  /* Copy into bounded scratch buffer and apply "..." truncation if exceeding MaxW */
  char RenderBuf[ELISH_MENU_LABEL_MAX + 4u];
  elish_u32 Len = 0u;
  while (Text[Len] != '\0' && Len < ELISH_MENU_LABEL_MAX - 1u) {
    RenderBuf[Len] = Text[Len];
    Len++;
  }
  RenderBuf[Len] = '\0';

  elish_i32 MaxSrc256 = (ScaleNum > 0u)
                           ? (elish_i32)(((elish_i64)MaxW * (elish_i64)ScaleDen * 256) / (elish_i64)ScaleNum)
                           : (MaxW * 256);
  if (ElishMeasureAscii256 (RenderBuf, Len) > MaxSrc256) {
    elish_i32 Ellipsis256 = ElishMeasureAscii256 ("...", 3u);
    elish_u32 FitLen = Len;
    while (FitLen > 0u && ElishMeasureAscii256 (RenderBuf, FitLen) + Ellipsis256 > MaxSrc256) {
      FitLen--;
    }
    /* Trim trailing space before ellipsis for clean visual rhythm */
    while (FitLen > 0u && RenderBuf[FitLen - 1u] == ' ') {
      FitLen--;
    }
    RenderBuf[FitLen + 0u] = '.';
    RenderBuf[FitLen + 1u] = '.';
    RenderBuf[FitLen + 2u] = '.';
    RenderBuf[FitLen + 3u] = '\0';
    Len = FitLen + 3u;
  }

  elish_i32 Pen256 = 0;
  elish_u8 Prev = 0u;
  for (elish_u32 i = 0u; i < Len; i++) {
    elish_u8 Ch = (elish_u8)RenderBuf[i];
    if (Ch < ELISH_FONT_ASCII_FIRST || Ch > ELISH_FONT_ASCII_LAST) {
      Ch = (elish_u8)'?';
    }
    if (Prev != 0u) {
      Pen256 += ElishLookupKern256 (Prev, Ch);
    }
    const ELISH_ASCII_GLYPH *G = ElishAsciiGlyph (Ch);
    if (G->Width > 0u && G->Height > 0u) {
      elish_i32 SrcX256 = Pen256 + ((elish_i32)G->BearingX << 8);
      elish_i32 Gx = DstX + ((ElishScaleI32 (SrcX256, ScaleNum, ScaleDen) + 128) >> 8);
      elish_i32 Gy = CenterY + ElishScaleI32 ((elish_i32)G->BearingY, ScaleNum, ScaleDen);
      ElishDrawAsciiGlyph (Fb, G, Gx, Gy, ScaleNum, ScaleDen, FgHex);
    }
    Pen256 += (elish_i32)G->Advance256;
    Prev = Ch;
  }
}

/* Draw one rounded matte card with analytical SDF border, optional left vertical
 * rounded accent pill (selected), optional 3px bottom countdown hairline, and dynamic label. */
static inline void
ElishDrawCard (
  const ELISH_FB          *Fb,
  const ELISH_MENU_LAYOUT *L,
  elish_u32                Index,
  elish_u32                IsSelected,
  elish_u32                ProgressPermille
  )
{
  const ELISH_RECT *R = &L->CardRect[Index];
  elish_u32 BgHex = IsSelected ? ELISH_COL_CARD_SEL_BG : ELISH_COL_CARD_UNS_BG;
  elish_u32 BdHex = IsSelected ? ELISH_COL_CARD_SEL_BD : ELISH_COL_CARD_UNS_BD;
  elish_u32 TxHex = IsSelected ? ELISH_COL_CARD_SEL_TX : ELISH_COL_CARD_UNS_TX;
  elish_u32 CanvasPx = ElishPackHex (Fb->Format, ELISH_COL_CANVAS);

  elish_i64 Cx256 = ((elish_i64)R->X * 2 + (elish_i64)R->W) << 7;
  elish_i64 Cy256 = ((elish_i64)R->Y * 2 + (elish_i64)R->H) << 7;
  elish_i64 Hx256 = (elish_i64)R->W << 7;
  elish_i64 Hy256 = (elish_i64)R->H << 7;
  elish_i64 Rad256 = L->CardRadius256;
  elish_i64 Bw256  = L->BorderWidth256;

  /* Optional left vertical accent pill SDF parameters (selected card only) */
  elish_i64 PillCx256 = (((elish_i64)(R->X + L->PillInsetX) * 2) + (elish_i64)L->PillWidth) << 7;
  elish_i64 PillCy256 = Cy256;
  elish_i64 PillHx256 = (elish_i64)L->PillWidth << 7;
  elish_i64 PillHy256 = (elish_i64)L->PillHeight << 7;
  elish_i64 PillRad256 = PillHx256;

  /* Optional 3px bottom progress hairline tucked cleanly along bottom edge of selected card */
  if (ProgressPermille > 1000u) { ProgressPermille = 1000u; }
  elish_i32 HairInsetX = L->PillInsetX;
  elish_i32 HairMaxW   = R->W - 2 * HairInsetX;
  if (HairMaxW < 0) { HairMaxW = 0; }
  elish_i32 HairW = (elish_i32)(((elish_i64)HairMaxW * (elish_i64)ProgressPermille + 500) / 1000);
  elish_u32 ShowHair = (IsSelected && ProgressPermille > 0u && HairW >= L->HairlineHeight) ? 1u : 0u;
  elish_i32 HairGapBot = ElishScaleI32 (8, L->ScaleNum, L->ScaleDen);
  if (HairGapBot < 4) { HairGapBot = 4; }
  elish_i32 HairY1 = R->Y + R->H - HairGapBot;
  elish_i32 HairY0 = HairY1 - L->HairlineHeight;
  elish_i32 HairX0 = R->X + HairInsetX;
  elish_i32 HairX1 = HairX0 + HairW;
  elish_i64 HairCx256  = ((elish_i64)HairX0 * 2 + (elish_i64)HairW) << 7;
  elish_i64 HairCy256  = ((elish_i64)HairY0 * 2 + (elish_i64)L->HairlineHeight) << 7;
  elish_i64 HairHx256  = (elish_i64)HairW << 7;
  elish_i64 HairHy256  = (elish_i64)L->HairlineHeight << 7;
  elish_i64 HairRad256 = HairHy256;

  elish_i32 Y0 = R->Y - 2;
  elish_i32 Y1 = R->Y + R->H + 2;
  elish_i32 X0 = R->X - 2;
  elish_i32 X1 = R->X + R->W + 2;
  if (X0 < 0) { X0 = 0; }
  if (Y0 < 0) { Y0 = 0; }
  if (X1 > (elish_i32)Fb->Width)  { X1 = (elish_i32)Fb->Width; }
  if (Y1 > (elish_i32)Fb->Height) { Y1 = (elish_i32)Fb->Height; }

  elish_i32 RadPxCeil = (elish_i32)((Rad256 + Bw256 + 511) >> 8);
  elish_i32 FastY0 = R->Y + RadPxCeil;
  elish_i32 FastY1 = R->Y + R->H - RadPxCeil;
  elish_i32 FastX0 = R->X + RadPxCeil;
  elish_i32 FastX1 = R->X + R->W - RadPxCeil;
  if (IsSelected) {
    elish_i32 PillRight = R->X + L->PillInsetX + L->PillWidth + 2;
    if (FastX0 < PillRight) { FastX0 = PillRight; }
  }
  elish_u32 BgPx = ElishPackHex (Fb->Format, BgHex);

  for (elish_i32 Py = Y0; Py < Y1; Py++) {
    elish_u32 *Row = Fb->Pixels + (elish_usize)Py * (elish_usize)Fb->Stride;
    elish_u32 InFastY = (Py >= FastY0 && Py < FastY1 && (!ShowHair || Py < (HairY0 - 2))) ? 1u : 0u;

    for (elish_i32 Px = X0; Px < X1; Px++) {
      if (InFastY && Px >= FastX0 && Px < FastX1) {
        Row[Px] = BgPx;
        continue;
      }

      elish_i64 D = ElishRoundedRectSdf256 (Px, Py, Cx256, Cy256, Hx256, Hy256, Rad256);
      elish_i32 OuterCov = ElishClampCov255 (D);
      if (OuterCov == 0) {
        Row[Px] = CanvasPx;
        continue;
      }

      elish_u32 Col = ElishBlendRgb (Fb->Format, CanvasPx, BdHex, (elish_u32)OuterCov);
      elish_i32 InnerCov = ElishClampCov255 (D + Bw256);
      if (InnerCov > 0) {
        Col = ElishBlendRgb (Fb->Format, Col, BgHex, (elish_u32)InnerCov);

        if (ShowHair && Py >= (HairY0 - 2) && Py < (HairY1 + 2) && Px >= (HairX0 - 2) && Px < (HairX1 + 2)) {
          elish_i64 Hd = ElishRoundedRectSdf256 (Px, Py, HairCx256, HairCy256, HairHx256, HairHy256, HairRad256);
          elish_i32 HairCov = ElishClampCov255 (Hd);
          if (HairCov > 0) {
            elish_u32 EffCov = ((elish_u32)HairCov * (elish_u32)InnerCov + 127u) / 255u;
            Col = ElishBlendRgb (Fb->Format, Col, ELISH_COL_ACCENT, EffCov);
          }
        }

        if (IsSelected) {
          elish_i64 Pd = ElishRoundedRectSdf256 (Px, Py, PillCx256, PillCy256, PillHx256, PillHy256, PillRad256);
          elish_i32 PillCov = ElishClampCov255 (Pd);
          if (PillCov > 0) {
            elish_u32 EffCov = ((elish_u32)PillCov * (elish_u32)InnerCov + 127u) / 255u;
            Col = ElishBlendRgb (Fb->Format, Col, ELISH_COL_ACCENT, EffCov);
          }
        }
      }
      Row[Px] = Col;
    }
  }

  /* Draw dynamic Inter Medium label optically centered vertically on the card */
  elish_i32 TextX    = R->X + L->TextInsetX;
  elish_i32 CenterY  = R->Y + (R->H / 2);
  elish_i32 MaxTextW = R->W - L->TextInsetX - L->TextRightPad;
  ElishDrawAsciiString (Fb, L->Labels[Index], TextX, CenterY, MaxTextW, L->ScaleNum, L->ScaleDen, TxHex);
}

/* Redraw ONLY the 3px bottom countdown hairline band inside the selected card.
 * Never touches card text, borders, pills, or unselected cards — eliminates
 * 10Hz countdown flicker completely. Outputs the exact modified dirty rect. */
static inline void
ElishMenuUpdateHairline (
  const ELISH_FB          *Fb,
  const ELISH_MENU_LAYOUT *L,
  elish_u32                Selected,
  elish_u32                ProgressPermille,
  ELISH_RECT              *OutDirtyRect
  )
{
  if (OutDirtyRect != NULL) {
    OutDirtyRect->X = 0; OutDirtyRect->Y = 0; OutDirtyRect->W = 0; OutDirtyRect->H = 0;
  }
  if (Fb == NULL || Fb->Pixels == NULL || L == NULL) {
    return;
  }
  elish_u32 Count = L->ItemCount;
  if (Count == 0u || Count > ELISH_MENU_MAX_ITEMS) {
    Count = ELISH_MENU_ITEM_COUNT;
  }
  if (Selected >= Count) {
    Selected = 0u;
  }

  const ELISH_RECT *R = &L->CardRect[Selected];
  if (ProgressPermille > 1000u) { ProgressPermille = 1000u; }

  elish_i32 HairInsetX = L->PillInsetX;
  elish_i32 HairMaxW   = R->W - 2 * HairInsetX;
  if (HairMaxW <= 0) {
    return;
  }
  elish_i32 HairW = (elish_i32)(((elish_i64)HairMaxW * (elish_i64)ProgressPermille + 500) / 1000);
  elish_u32 ShowHair = (ProgressPermille > 0u && HairW >= L->HairlineHeight) ? 1u : 0u;
  elish_i32 HairGapBot = ElishScaleI32 (8, L->ScaleNum, L->ScaleDen);
  if (HairGapBot < 4) { HairGapBot = 4; }
  elish_i32 HairY1 = R->Y + R->H - HairGapBot;
  elish_i32 HairY0 = HairY1 - L->HairlineHeight;
  elish_i32 HairX0 = R->X + HairInsetX;
  elish_i32 HairX1 = HairX0 + HairW;

  elish_i32 DirtyX0 = HairX0 - 2;
  elish_i32 DirtyX1 = HairX0 + HairMaxW + 2;
  elish_i32 DirtyY0 = HairY0 - 2;
  elish_i32 DirtyY1 = HairY1 + 2;
  if (DirtyX0 < 0) { DirtyX0 = 0; }
  if (DirtyY0 < 0) { DirtyY0 = 0; }
  if (DirtyX1 > (elish_i32)Fb->Width)  { DirtyX1 = (elish_i32)Fb->Width; }
  if (DirtyY1 > (elish_i32)Fb->Height) { DirtyY1 = (elish_i32)Fb->Height; }
  if (DirtyX0 >= DirtyX1 || DirtyY0 >= DirtyY1) {
    return;
  }

  elish_u32 CanvasPx = ElishPackHex (Fb->Format, ELISH_COL_CANVAS);
  elish_i64 Cx256  = ((elish_i64)R->X * 2 + (elish_i64)R->W) << 7;
  elish_i64 Cy256  = ((elish_i64)R->Y * 2 + (elish_i64)R->H) << 7;
  elish_i64 Hx256  = (elish_i64)R->W << 7;
  elish_i64 Hy256  = (elish_i64)R->H << 7;
  elish_i64 Rad256 = L->CardRadius256;
  elish_i64 Bw256  = L->BorderWidth256;

  elish_i64 PillCx256  = (((elish_i64)(R->X + L->PillInsetX) * 2) + (elish_i64)L->PillWidth) << 7;
  elish_i64 PillCy256  = Cy256;
  elish_i64 PillHx256  = (elish_i64)L->PillWidth << 7;
  elish_i64 PillHy256  = (elish_i64)L->PillHeight << 7;
  elish_i64 PillRad256 = PillHx256;

  elish_i64 HairCx256  = ((elish_i64)HairX0 * 2 + (elish_i64)HairW) << 7;
  elish_i64 HairCy256  = ((elish_i64)HairY0 * 2 + (elish_i64)L->HairlineHeight) << 7;
  elish_i64 HairHx256  = (elish_i64)HairW << 7;
  elish_i64 HairHy256  = (elish_i64)L->HairlineHeight << 7;
  elish_i64 HairRad256 = HairHy256;

  for (elish_i32 Py = DirtyY0; Py < DirtyY1; Py++) {
    elish_u32 *Row = Fb->Pixels + (elish_usize)Py * (elish_usize)Fb->Stride;
    for (elish_i32 Px = DirtyX0; Px < DirtyX1; Px++) {
      elish_i64 D = ElishRoundedRectSdf256 (Px, Py, Cx256, Cy256, Hx256, Hy256, Rad256);
      elish_i32 OuterCov = ElishClampCov255 (D);
      if (OuterCov == 0) {
        Row[Px] = CanvasPx;
        continue;
      }
      elish_u32 Col = ElishBlendRgb (Fb->Format, CanvasPx, ELISH_COL_CARD_SEL_BD, (elish_u32)OuterCov);
      elish_i32 InnerCov = ElishClampCov255 (D + Bw256);
      if (InnerCov > 0) {
        Col = ElishBlendRgb (Fb->Format, Col, ELISH_COL_CARD_SEL_BG, (elish_u32)InnerCov);
        if (ShowHair && Px >= (HairX0 - 2) && Px < (HairX1 + 2)) {
          elish_i64 Hd = ElishRoundedRectSdf256 (Px, Py, HairCx256, HairCy256, HairHx256, HairHy256, HairRad256);
          elish_i32 HairCov = ElishClampCov255 (Hd);
          if (HairCov > 0) {
            elish_u32 EffCov = ((elish_u32)HairCov * (elish_u32)InnerCov + 127u) / 255u;
            Col = ElishBlendRgb (Fb->Format, Col, ELISH_COL_ACCENT, EffCov);
          }
        }
        elish_i64 Pd = ElishRoundedRectSdf256 (Px, Py, PillCx256, PillCy256, PillHx256, PillHy256, PillRad256);
        elish_i32 PillCov = ElishClampCov255 (Pd);
        if (PillCov > 0) {
          elish_u32 EffCov = ((elish_u32)PillCov * (elish_u32)InnerCov + 127u) / 255u;
          Col = ElishBlendRgb (Fb->Format, Col, ELISH_COL_ACCENT, EffCov);
        }
      }
      Row[Px] = Col;
    }
  }

  if (OutDirtyRect != NULL) {
    OutDirtyRect->X = DirtyX0;
    OutDirtyRect->Y = DirtyY0;
    OutDirtyRect->W = DirtyX1 - DirtyX0;
    OutDirtyRect->H = DirtyY1 - DirtyY0;
  }
}

/* Clear the ENTIRE framebuffer (including any scanline stride padding) to pure solid black (0x00000000). */
static inline void
ElishMenuClearFramebuffer (const ELISH_FB *Fb)
{
  if (Fb == NULL || Fb->Pixels == NULL || Fb->Height == 0u || Fb->Stride == 0u) {
    return;
  }
  elish_usize TotalPixels = (elish_usize)Fb->Height * (elish_usize)Fb->Stride;
  for (elish_usize i = 0u; i < TotalPixels; i++) {
    Fb->Pixels[i] = 0x00000000u;
  }
}

/* Render ONLY the option cards (fast dirty-rect update on key press or countdown tick). */
static inline void
ElishMenuRenderCards (
  const ELISH_FB          *Fb,
  const ELISH_MENU_LAYOUT *L,
  elish_u32                Selected,
  elish_u32                ProgressPermille
  )
{
  if (Fb == NULL || Fb->Pixels == NULL || L == NULL) {
    return;
  }
  elish_u32 Count = L->ItemCount;
  if (Count == 0u || Count > ELISH_MENU_MAX_ITEMS) {
    Count = ELISH_MENU_ITEM_COUNT;
  }
  if (Selected >= Count) {
    Selected = 0u;
  }
  for (elish_u32 i = 0u; i < Count; i++) {
    elish_u32 IsSel = (i == Selected) ? 1u : 0u;
    ElishDrawCard (Fb, L, i, IsSel, IsSel ? ProgressPermille : 0u);
  }
}

/* Full-screen render of Xiaomi Pad 5 Pro with arbitrary dynamic ASCII OS labels (1..7 cards). */
static inline void
ElishMenuRenderDynamic (
  const ELISH_FB    *Fb,
  elish_u32          ItemCount,
  const char *const  *Labels,
  elish_u32          Selected,
  elish_u32          ProgressPermille,
  ELISH_MENU_LAYOUT *OutLayout
  )
{
  if (Fb == NULL || Fb->Pixels == NULL || Fb->Width == 0u || Fb->Height == 0u || Fb->Stride < Fb->Width) {
    return;
  }
  ELISH_MENU_LAYOUT Local;
  ELISH_MENU_LAYOUT *L = (OutLayout != NULL) ? OutLayout : &Local;
  ElishComputeLayoutDynamic (Fb->Width, Fb->Height, ItemCount, Labels, L);

  /* 1. Fill 100% of screen with solid deep matte obsidian (#0B0D12) */
  ElishFillRectSolid (Fb, 0, 0, (elish_i32)Fb->Width, (elish_i32)Fb->Height, ELISH_COL_CANVAS);

  /* The title is ASCII text drawn from the shared Inter atlas, not a baked logo. */
  ElishDrawAsciiString (Fb, ELISH_MENU_TITLE, L->TitleRect.X,
                       L->TitleRect.Y + L->TitleRect.H / 2, L->TitleRect.W + 2,
                       L->ScaleNum * 52u, L->ScaleDen * 29u, ELISH_COL_TITLE);

  /* 3. Render selectable dynamic OS cards */
  ElishMenuRenderCards (Fb, L, Selected, ProgressPermille);
}

/* Backward-compatible 2-item wrapper: "Windows" (0) and "Android" (1). */
static inline void
ElishMenuRenderFull (
  const ELISH_FB    *Fb,
  elish_u32          Selected,
  elish_u32          ProgressPermille,
  ELISH_MENU_LAYOUT *OutLayout
  )
{
  static const char *const DefaultLabels[2] = { "Windows 11", "Switch Slot" };
  ElishMenuRenderDynamic (Fb, 2u, DefaultLabels, Selected, ProgressPermille, OutLayout);
}

#endif /* ELISH_BOOT_MENU_H */
