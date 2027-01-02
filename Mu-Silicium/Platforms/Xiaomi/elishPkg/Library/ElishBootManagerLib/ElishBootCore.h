// SPDX-License-Identifier: MIT
#ifndef ELISH_BOOT_CORE_H
#define ELISH_BOOT_CORE_H
#include "ElishSlotCore.h"

// SM8250 elish currently runs Android v3 and Mu v1 boot images.
// Read at least 8192 bytes; v0..2 use page_size, v3..4 use a fixed 4096 page.
static inline ELISH_BOOTIMG_KIND
ElishClassifyBootImage (const elish_u8 *H, elish_usize Len, elish_u64 PartitionBytes)
{
  static const char Magic[] = "ANDROID!";
  if (Len < 8192u) { return ElishBootImgUnknown; }
  for (unsigned i = 0; i < 8; i++) { if (H[i] != (elish_u8)Magic[i]) { return ElishBootImgUnknown; } }
  elish_u32 Ver = ElishReadLe32 (H + 40);
  elish_u32 Size = ElishReadLe32 (H + 8);
  elish_u32 Page = Ver >= 3 ? 4096u : ElishReadLe32 (H + 36);
  if (Ver > 4 || (Page != 2048u && Page != 4096u) || Size < 64u ||
      Size > PartitionBytes || Page > PartitionBytes - Size) { return ElishBootImgUnknown; }
  // Mu's build_uefi.py supplies Resources/ramdisk (the five bytes "dummy").
  // The disk reader additionally verifies those bytes before any slot update.
  elish_u32 Ramdisk = ElishReadLe32 (H + 16);
  elish_u64 RamdiskOffset = (elish_u64)Page +
    (((elish_u64)Size + Page - 1u) / Page) * Page;
  if (Ver <= 2 && Size >= 0x20000u && Size < ELISH_UEFI_MAX_KERNEL_SIZE &&
      (Ramdisk == 0 || Ramdisk == 5) && ElishReadLe32 (H + 24) == 0 &&
      RamdiskOffset <= PartitionBytes && Ramdisk <= PartitionBytes - RamdiskOffset &&
      H[Page] == 0x1f && H[Page + 1] == 0x8b && H[Page + 2] == 8) { return ElishBootImgUefi; }
  if (Size > ELISH_UEFI_MAX_KERNEL_SIZE &&
      ((H[Page+56]=='A' && H[Page+57]=='R' && H[Page+58]=='M' && H[Page+59]==0x64) ||
       (H[Page]==0x1f && H[Page+1]==0x8b && H[Page+2]==8))) { return ElishBootImgAndroid; }
  return ElishBootImgUnknown;
}
#endif
