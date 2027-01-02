// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ELISH_MENU_DISPLAY_H
#define ELISH_MENU_DISPLAY_H
#include "ElishBootMenu.h"

// Logical landscape -> native portrait, clockwise 90 (CCW 270), matching
// the existing elish kShim orientation. Copy only the logical dirty rectangle.
// Native may be the GOP framebuffer or a BGRX buffer for GOP->Blt.
static inline elish_u32
ElishPresentPixels (const ELISH_FB *Logical, ELISH_FB *Native, elish_u32 Rotate,
                    const ELISH_RECT *Dirty, ELISH_RECT *Written)
{
  Written->X = Written->Y = Written->W = Written->H = 0;
  if (Logical->Pixels == NULL || Native->Pixels == NULL ||
      Logical->Stride < Logical->Width || Native->Stride < Native->Width ||
      Logical->Format != Native->Format ||
      (Rotate ? (Logical->Width != Native->Height || Logical->Height != Native->Width) :
                (Logical->Width != Native->Width || Logical->Height != Native->Height))) { return 0; }
  elish_i64 X0 = 0, Y0 = 0, X1 = Logical->Width, Y1 = Logical->Height;
  if (Dirty != NULL) {
    X0 = Dirty->X; Y0 = Dirty->Y;
    X1 = X0 + Dirty->W; Y1 = Y0 + Dirty->H;
    if (X0 < 0) { X0 = 0; }
    if (Y0 < 0) { Y0 = 0; }
    if (X1 > Logical->Width) { X1 = Logical->Width; }
    if (Y1 > Logical->Height) { Y1 = Logical->Height; }
  }
  if (X1 <= X0 || Y1 <= Y0) { return 0; }
  Written->X = Rotate ? (elish_i32)(Native->Width - Y1) : (elish_i32)X0;
  Written->Y = Rotate ? (elish_i32)X0 : (elish_i32)Y0;
  Written->W = (elish_i32)(Rotate ? Y1 - Y0 : X1 - X0);
  Written->H = (elish_i32)(Rotate ? X1 - X0 : Y1 - Y0);
  for (elish_i32 Y = Written->Y; Y < Written->Y + Written->H; Y++) {
    for (elish_i32 X = Written->X; X < Written->X + Written->W; X++) {
      elish_u32 Sx = Rotate ? (elish_u32)Y : (elish_u32)X;
      elish_u32 Sy = Rotate ? Native->Width - 1u - (elish_u32)X : (elish_u32)Y;
      Native->Pixels[(elish_usize)Y * Native->Stride + X] =
        Logical->Pixels[(elish_usize)Sy * Logical->Stride + Sx];
    }
  }
  return 1;
}
#endif
