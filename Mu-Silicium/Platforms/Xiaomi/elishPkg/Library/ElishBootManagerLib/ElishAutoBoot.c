// SPDX-License-Identifier: AGPL-3.0-or-later
// Derived menu/discovery implementation; see ORIGIN.md and LICENSE.Upstream.
// Hardware, disk transactions and reboot are implemented for elish separately.
#include <Guid/FileInfo.h>
#include <Guid/GlobalVariable.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextIn.h>
#include <Library/UefiBootManagerLib.h>
#include "../../Include/ElishBootGuard.h"
#define ELISH_UEFI_TYPES 1
#include "ElishBootMenu.h"
#include "ElishMenuDisplay.h"
#include "ElishBootConfig.h"
#include "ElishMenuEntries.h"
#include "ElishBootCore.h"
#include "ElishBootStorage.h"
#include "ElishEfiBoot.h"

/* Locate active UEFI Graphics Output Protocol (GOP). */
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL *
ElishLocateGop (VOID)
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop = NULL;
  if (gST != NULL && gST->ConsoleOutHandle != NULL) {
    if (!EFI_ERROR (gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) &&
        Gop != NULL && Gop->Mode != NULL && Gop->Mode->Info != NULL) {
      return Gop;
    }
    Gop = NULL;
  }
  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop)) &&
      Gop != NULL && Gop->Mode != NULL && Gop->Mode->Info != NULL) {
    return Gop;
  }
  return NULL;
}

/* Completely hide/clear the entire display to pure solid black (0x00000000)
 * before booting Windows/Linux or rebooting to Android. */
STATIC VOID
ElishClearScreenToBlack (IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop)
{
  if (Gop == NULL) {
    Gop = ElishLocateGop ();
  }

  if (Gop != NULL && Gop->Mode != NULL && Gop->Mode->Info != NULL) {
    UINT32 Width  = Gop->Mode->Info->HorizontalResolution;
    UINT32 Height = Gop->Mode->Info->VerticalResolution;
    UINT32 Stride = Gop->Mode->Info->PixelsPerScanLine;
    if (Stride < Width) {
      Stride = Width;
    }

    if (Gop->Mode->FrameBufferBase != 0 && Gop->Mode->FrameBufferSize > 0 &&
        Gop->Mode->Info->PixelFormat != PixelBltOnly) {
      UINTN ExpectedBytes = (UINTN)Height * (UINTN)Stride * sizeof (UINT32);
      if (Gop->Mode->FrameBufferSize >= ExpectedBytes && ExpectedBytes > 0) {
        ELISH_FB DirectFb;
        DirectFb.Pixels = (UINT32 *)(UINTN)Gop->Mode->FrameBufferBase;
        DirectFb.Width  = Width;
        DirectFb.Height = Height;
        DirectFb.Stride = Stride;
        DirectFb.Format = ElishPixelBgrx;
        ElishMenuClearFramebuffer (&DirectFb);
      } else {
        ZeroMem ((VOID *)(UINTN)Gop->Mode->FrameBufferBase, (UINTN)Gop->Mode->FrameBufferSize);
      }
      WriteBackDataCacheRange ((VOID *)(UINTN)Gop->Mode->FrameBufferBase, (UINTN)Gop->Mode->FrameBufferSize);
    }

    if (Width > 0 && Height > 0 && Gop->Blt != NULL) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL BlackPixel;
      ZeroMem (&BlackPixel, sizeof (BlackPixel));
      (VOID)Gop->Blt (
                   Gop,
                   &BlackPixel,
                   EfiBltVideoFill,
                   0,
                   0,
                   0,
                   0,
                   Width,
                   Height,
                   0
                   );
    }
  }

  if (gST != NULL && gST->ConOut != NULL) {
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
    gST->ConOut->SetAttribute (gST->ConOut, EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK);
    gST->ConOut->ClearScreen (gST->ConOut);
  }
}

/* Present logical landscape pixels without changing the GOP mode handed to the OS. */
STATIC VOID
ElishPresentMenu (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
  IN CONST ELISH_FB *Fb,
  IN ELISH_FB *Native,
  IN BOOLEAN UseBltOnly,
  IN CONST ELISH_RECT *DirtyRect OPTIONAL
  )
{
  if (Gop == NULL) { return; }
  ELISH_RECT Written;
  if (!ElishPresentPixels (Fb, Native, Native->Height > Native->Width, DirtyRect, &Written)) { return; }
  if (UseBltOnly) {
    (VOID)Gop->Blt (Gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Native->Pixels,
             EfiBltBufferToVideo, Written.X, Written.Y, Written.X, Written.Y,
             Written.W, Written.H, (UINTN)Native->Stride * sizeof (UINT32));
  } else {
    UINT32 *Start = Native->Pixels + (UINTN)Written.Y * Native->Stride;
    WriteBackDataCacheRange (Start, (UINTN)Written.H * Native->Stride * sizeof (UINT32));
  }
}

STATIC BOOLEAN
ElishPollKey (OUT EFI_INPUT_KEY *Key)
{
  UINTN HandleCount = 0;
  EFI_HANDLE *Handles = NULL;
  if (gST->ConIn != NULL && !EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, Key))) {
    return TRUE;
  }
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &HandleCount, &Handles))) {
    BOOLEAN Got = FALSE;
    for (UINTN I = 0; I < HandleCount && !Got; I++) {
      EFI_SIMPLE_TEXT_INPUT_PROTOCOL *In = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleTextInProtocolGuid, (VOID **)&In))) {
        if (!EFI_ERROR (In->ReadKeyStroke (In, Key))) {
          Got = TRUE;
        }
      }
    }
    FreePool (Handles);
    return Got;
  }
  return FALSE;
}

/* ---------- Dynamic Multi-OS Discovery ---------- */

typedef struct {
  ELISH_ENTRY_ACTION Action;
  CHAR8               Label[ELISH_MENU_LABEL_MAX];
  EFI_HANDLE          FsHandle;
  UINT32              FsIndex;
  CHAR16              EfiPath[ELISH_CFG_PATH_CAP];
  CHAR8               EfiPathAscii[ELISH_CFG_PATH_CAP];
} ELISH_MENU_ITEM;

typedef struct {
  CHAR8 Label[ELISH_MENU_LABEL_MAX];
  CHAR8 EfiPath[ELISH_CFG_PATH_CAP];
} ELISH_NVRAM_HINT;

STATIC VOID
ElishUtf16ToAscii (IN CONST CHAR16 *Src, OUT CHAR8 *Dst, IN UINTN DstCap)
{
  if (Dst == NULL || DstCap == 0) { return; }
  UINTN I = 0;
  if (Src != NULL) {
    while (Src[I] != L'\0' && I + 1 < DstCap) {
      CHAR16 Ch = Src[I];
      Dst[I] = (Ch >= 0x20 && Ch <= 0x7E) ? (CHAR8)Ch : '?';
      I++;
    }
  }
  Dst[I] = '\0';
}

STATIC VOID
ElishAsciiToUtf16 (IN CONST CHAR8 *Src, OUT CHAR16 *Dst, IN UINTN DstCap)
{
  if (Dst == NULL || DstCap == 0) { return; }
  UINTN I = 0;
  if (Src != NULL) {
    while (Src[I] != '\0' && I + 1 < DstCap) {
      Dst[I] = (CHAR16)(UINT8)Src[I];
      I++;
    }
  }
  Dst[I] = L'\0';
}

STATIC BOOLEAN
ElishFileExistsOnRoot (IN EFI_FILE_PROTOCOL *Root, IN CONST CHAR16 *Path)
{
  EFI_FILE_PROTOCOL *File = NULL;
  if (Root == NULL || Path == NULL || Path[0] == L'\0') { return FALSE; }
  if (!EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0))) {
    File->Close (File);
    return TRUE;
  }
  return FALSE;
}

STATIC UINTN
ElishReadSmallFile (IN EFI_FILE_PROTOCOL *Root, IN CONST CHAR16 *Path, OUT UINT8 *Buf, IN UINTN MaxBytes)
{
  EFI_FILE_PROTOCOL *File = NULL;
  if (Root == NULL || Path == NULL || Buf == NULL || MaxBytes == 0) { return 0; }
  if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0))) {
    return 0;
  }
  UINTN ReadSz = MaxBytes;
  EFI_STATUS St = File->Read (File, &ReadSz, Buf);
  File->Close (File);
  return EFI_ERROR (St) ? 0 : ReadSz;
}

/* Read UEFI NVRAM BootOrder + Boot#### descriptions & file paths as dynamic label hints. */
STATIC UINT32
ElishLoadNvramBootHints (OUT ELISH_NVRAM_HINT *Hints, IN UINT32 MaxHints)
{
  if (Hints == NULL || MaxHints == 0 || gRT == NULL) { return 0U; }
  UINT16 BootOrder[32];
  UINTN  OrderSz = sizeof (BootOrder);
  if (EFI_ERROR (gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, NULL, &OrderSz, BootOrder))) {
    return 0U;
  }
  UINTN OrderCount = OrderSz / sizeof (UINT16);
  UINT32 Found = 0U;
  UINT8 *OptBuf = AllocatePool (2048);
  if (OptBuf == NULL) { return 0U; }

  for (UINTN I = 0; I < OrderCount && Found < MaxHints; I++) {
    CHAR16 VarName[16];
    UnicodeSPrint (VarName, sizeof (VarName), L"Boot%04X", BootOrder[I]);
    UINTN OptSz = 2048;
    if (EFI_ERROR (gRT->GetVariable (VarName, &gEfiGlobalVariableGuid, NULL, &OptSz, OptBuf)) || OptSz < 10) {
      continue;
    }
    UINT16 FpLen = *(UINT16 *)(OptBuf + 4);
    CONST CHAR16 *Desc = (CONST CHAR16 *)(OptBuf + 6);
    UINTN DescChars = 0;
    while ((6 + (DescChars + 1) * 2) <= OptSz && Desc[DescChars] != L'\0') {
      DescChars++;
    }
    UINTN DpOff = 6 + (DescChars + 1) * 2;
    if (DescChars == 0 || DpOff > OptSz || DpOff + FpLen > OptSz) {
      continue;
    }
    /* Walk EFI_DEVICE_PATH nodes looking for MEDIA_FILEPATH_DP (Type=4, SubType=4) */
    UINTN Pos = DpOff;
    UINTN End = DpOff + FpLen;
    while (Pos + 4 <= End) {
      UINT8  Type = OptBuf[Pos + 0];
      UINT8  Sub  = OptBuf[Pos + 1];
      UINT16 Len  = *(UINT16 *)(OptBuf + Pos + 2);
      if (Len < 4 || Pos + Len > End || Type == 0x7F) {
        break;
      }
      if (Type == 4 && Sub == 4 && Len >= 6 && (Len & 1U) == 0 &&
          OptBuf[Pos + Len - 2] == 0 && OptBuf[Pos + Len - 1] == 0) {
        ElishUtf16ToAscii (Desc, Hints[Found].Label, sizeof (Hints[Found].Label));
        ElishUtf16ToAscii ((CONST CHAR16 *)(OptBuf + Pos + 4), Hints[Found].EfiPath, sizeof (Hints[Found].EfiPath));
        if (Hints[Found].Label[0] != '\0' && Hints[Found].EfiPath[0] != '\0') {
          Found++;
        }
        break;
      }
      Pos += Len;
    }
  }
  FreePool (OptBuf);
  return Found;
}

STATIC CONST CHAR8 *
ElishFindNvramLabelForPath (IN CONST ELISH_NVRAM_HINT *Hints, IN UINT32 HintCount, IN CONST CHAR8 *EfiPath)
{
  for (UINT32 I = 0; I < HintCount; I++) {
    CONST CHAR8 *Hp = Hints[I].EfiPath;
    CONST CHAR8 *Ep = EfiPath;
    if (Hp[0] == '\\') { Hp++; }
    if (Ep[0] == '\\') { Ep++; }
    if (ElishStrCaseEq (Hp, Ep)) {
      return Hints[I].Label;
    }
  }
  return NULL;
}

STATIC BOOLEAN
ElishHasEfiPathAlready (IN CONST ELISH_MENU_ITEM *Items, IN UINT32 Count, IN EFI_HANDLE FsHandle, IN CONST CHAR8 *EfiPath)
{
  CONST CHAR8 *Ep = (EfiPath[0] == '\\') ? (EfiPath + 1) : EfiPath;
  for (UINT32 I = 0; I < Count; I++) {
    if (Items[I].Action != ElishActionEfi || Items[I].FsHandle != FsHandle) { continue; }
    CONST CHAR8 *Ip = (Items[I].EfiPathAscii[0] == '\\') ? (Items[I].EfiPathAscii + 1) : Items[I].EfiPathAscii;
    if (ElishStrCaseEq (Ip, Ep)) {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC VOID
ElishAddEfiEntry (
  IN OUT ELISH_MENU_ITEM *Items,
  IN OUT UINT32           *Count,
  IN     UINT32            MaxItems,
  IN     EFI_HANDLE        FsHandle,
  IN     UINT32            FsIndex,
  IN     CONST CHAR8      *Label,
  IN     CONST CHAR8      *EfiPathAscii
  )
{
  if (MaxItems == 0 || Label == NULL || Label[0] == '\0' || EfiPathAscii == NULL || EfiPathAscii[0] == '\0') {
    return;
  }
  if (ElishHasEfiPathAlready (Items, *Count, FsHandle, EfiPathAscii)) {
    return;
  }
  if (*Count >= MaxItems) {
    if (!ElishStrCaseEq (EfiPathAscii, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi")) { return; }
    for (UINT32 I = 0; I < *Count; I++) {
      if (ElishStrCaseEq (Items[I].EfiPathAscii, EfiPathAscii)) { return; }
    }
    // A full custom/BLS list must not hide the installed Windows recovery path.
    (*Count)--;
  }
  ELISH_MENU_ITEM *It = &Items[*Count];
  ZeroMem (It, sizeof (*It));
  It->Action   = ElishActionEfi;
  It->FsHandle = FsHandle;
  It->FsIndex  = FsIndex;
  ElishCopyLabel (It->Label, sizeof (It->Label), Label);
  ElishStrCopy (It->EfiPathAscii, sizeof (It->EfiPathAscii), EfiPathAscii);
  ElishAsciiToUtf16 (EfiPathAscii, It->EfiPath, ELISH_CFG_PATH_CAP);
  (*Count)++;
}

/* Score candidate .efi binary names inside \EFI\<Vendor>\ (higher = better primary bootloader). */
STATIC UINT32
ElishScoreEfiBinary (IN CONST CHAR8 *Name)
{
  if (!ElishStrEndsWithCase (Name, ".efi")) { return 0U; }
  /* Skip helper/fallback/memory-test utilities */
  if (ElishStrCaseEq (Name, "fbaa64.efi") || ElishStrCaseEq (Name, "mmaa64.efi") ||
      ElishStrCaseContains (Name, "memtest") || ElishStrCaseContains (Name, "bootmgr")) {
    return 0U;
  }
  if (ElishStrCaseEq (Name, "bootmgfw.efi"))         { return 100U; }
  if (ElishStrCaseEq (Name, "shimaa64.efi"))         { return 90U; }
  if (ElishStrCaseEq (Name, "grubaa64.efi"))         { return 85U; }
  if (ElishStrCaseEq (Name, "systemd-bootaa64.efi")) { return 80U; }
  if (ElishStrCaseEq (Name, "refind_aa64.efi"))      { return 75U; }
  if (ElishStrCaseEq (Name, "bootaa64.efi"))         { return 70U; }
  if (ElishStrCaseContains (Name, "grub"))           { return 60U; }
  if (ElishStrCaseContains (Name, "shim"))           { return 55U; }
  return 20U;
}

/* Find the best primary .efi file inside an open directory handle. */
STATIC BOOLEAN
ElishFindBestEfiInDir (IN EFI_FILE_PROTOCOL *Dir, OUT CHAR8 *OutFileName, IN UINT32 Cap)
{
  if (Dir == NULL || OutFileName == NULL || Cap == 0) { return FALSE; }
  OutFileName[0] = '\0';
  UINT32 BestScore = 0U;
  UINTN  InfoCap = 512;
  UINT8 *InfoBuf = AllocatePool (InfoCap);
  if (InfoBuf == NULL) { return FALSE; }

  for (UINT32 Guard = 0; Guard < 64U; Guard++) {
    UINTN Sz = InfoCap;
    EFI_STATUS St = Dir->Read (Dir, &Sz, InfoBuf);
    if (EFI_ERROR (St) || Sz == 0) { break; }
    EFI_FILE_INFO *Info = (EFI_FILE_INFO *)InfoBuf;
    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) { continue; }
    CHAR8 Name[64];
    ElishUtf16ToAscii (Info->FileName, Name, sizeof (Name));
    UINT32 Score = ElishScoreEfiBinary (Name);
    if (Score > BestScore) {
      BestScore = Score;
      ElishStrCopy (OutFileName, Cap, Name);
    }
  }
  FreePool (InfoBuf);
  return (BestScore > 0U);
}

STATIC VOID
ElishPrintMenuItem (CONST CHAR8 *Label, BOOLEAN Selected)
{
  CONST CHAR16 *Wide = NULL;
  if (ElishLabelEquals (Label, ELISH_LABEL_SLOT)) { Wide = L"\u5207\u6362\u5361\u69fd"; }
  if (ElishLabelEquals (Label, ELISH_LABEL_FASTBOOT)) { Wide = L"\u91cd\u542f\u5230Fastboot"; }
  if (ElishLabelEquals (Label, ELISH_LABEL_STORAGE)) { Wide = L"USB\u5927\u5bb9\u91cf\u5b58\u50a8\u6a21\u5f0f"; }
  if (ElishLabelEquals (Label, ELISH_LABEL_FIRMWARE)) { Wide = L"UEFI\u83dc\u5355"; }
  if (ElishLabelEquals (Label, ELISH_LABEL_SHUTDOWN)) { Wide = L"\u5173\u673a"; }
  if (Wide != NULL) { Print (L"  %s %s\r\n", Selected ? L">" : L" ", Wide); }
  else { Print (L"  %s %a\r\n", Selected ? L">" : L" ", Label); }
}

/* Full-screen GOP Xiaomi Pad 5 Pro using dynamic Inter ASCII labels. */
STATIC UINT32
ElishShowDynamicBootMenu (
  IN CONST ELISH_MENU_ITEM *Items,
  IN UINT32                  ItemCount,
  IN UINT32                  DefaultIndex,
  IN UINT32                  TimeoutSec,
  IN BOOLEAN                 AutoBootImmediate
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop = ElishLocateGop ();
  if (ItemCount == 0U) {
    ElishClearScreenToBlack (Gop);
    return 0U;
  }
  if (DefaultIndex >= ItemCount) {
    DefaultIndex = 0U;
  }
  if (AutoBootImmediate) {
    ElishClearScreenToBlack (Gop);
    return DefaultIndex;
  }

  CONST CHAR8 *LabelPtrs[ELISH_MENU_MAX_ITEMS];
  for (UINT32 I = 0U; I < ItemCount && I < ELISH_MENU_MAX_ITEMS; I++) {
    LabelPtrs[I] = Items[I].Label;
  }

  if (gST != NULL && gST->ConOut != NULL) {
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
  }

  for (UINTN Drain = 0; Drain < 16; Drain++) {
    EFI_INPUT_KEY Junk;
    if (!ElishPollKey (&Junk)) { break; }
  }

  ELISH_FB Fb;
  ZeroMem (&Fb, sizeof (Fb));
  BOOLEAN UseGop = FALSE;
  BOOLEAN UseBltOnly = FALSE;
  UINT32 *BltBuf = NULL;
  UINT32 *NativeBltBuf = NULL;
  ELISH_FB Native;
  ZeroMem (&Native, sizeof (Native));

  if (Gop != NULL && Gop->Mode != NULL && Gop->Mode->Info != NULL &&
      Gop->Mode->Info->HorizontalResolution > 0 && Gop->Mode->Info->VerticalResolution > 0) {
    UINT32 Width  = Gop->Mode->Info->HorizontalResolution;
    UINT32 Height = Gop->Mode->Info->VerticalResolution;
    UINT32 Stride = Gop->Mode->Info->PixelsPerScanLine;
    if (Stride < Width) { Stride = Width; }

    BOOLEAN DirectOk = FALSE;
    ELISH_PIXEL_FORMAT PixFmt = ElishPixelBgrx;
    if (Gop->Mode->FrameBufferBase != 0 &&
        Gop->Mode->FrameBufferSize >= (UINTN)Height * (UINTN)Stride * sizeof (UINT32)) {
      if (Gop->Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
        PixFmt   = ElishPixelBgrx;
        DirectOk = TRUE;
      } else if (Gop->Mode->Info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor) {
        PixFmt   = ElishPixelRgbx;
        DirectOk = TRUE;
      } else if (Gop->Mode->Info->PixelFormat == PixelBitMask) {
        if (Gop->Mode->Info->PixelInformation.RedMask == 0x000000FFU &&
            Gop->Mode->Info->PixelInformation.GreenMask == 0x0000FF00U &&
            Gop->Mode->Info->PixelInformation.BlueMask == 0x00FF0000U) {
          PixFmt   = ElishPixelRgbx;
          DirectOk = TRUE;
        } else if (Gop->Mode->Info->PixelInformation.BlueMask == 0x000000FFU &&
                   Gop->Mode->Info->PixelInformation.GreenMask == 0x0000FF00U &&
                   Gop->Mode->Info->PixelInformation.RedMask == 0x00FF0000U) {
          PixFmt   = ElishPixelBgrx;
          DirectOk = TRUE;
        }
      }
    }

    // Always draw into a logical shadow buffer: portrait GOP becomes landscape.
    BOOLEAN Rotate = Height > Width;
    Fb.Width = Rotate ? Height : Width;
    Fb.Height = Rotate ? Width : Height;
    Fb.Stride = Fb.Width;
    Fb.Format = DirectOk ? PixFmt : ElishPixelBgrx;
    BltBuf = AllocatePool ((UINTN)Fb.Height * Fb.Stride * sizeof (UINT32));
    Fb.Pixels = BltBuf;
    Native.Width = Width; Native.Height = Height; Native.Format = Fb.Format;
    if (DirectOk) {
      Native.Pixels = (UINT32 *)(UINTN)Gop->Mode->FrameBufferBase;
      Native.Stride = Stride;
      UseGop = BltBuf != NULL;
    } else if (Gop->Blt != NULL && BltBuf != NULL) {
      NativeBltBuf = AllocatePool ((UINTN)Width * Height * sizeof (UINT32));
      Native.Pixels = NativeBltBuf; Native.Stride = Width;
      UseGop = NativeBltBuf != NULL;
      UseBltOnly = TRUE;
    }
  }

  UINT32  Selected = DefaultIndex;
  BOOLEAN Countdown = (TimeoutSec > 0U);
  UINT32  ElapsedSlices = 0U;
  UINT32  TotalSlices = TimeoutSec * 20U; /* 50ms per slice */
  ELISH_MENU_LAYOUT Layout;
  ZeroMem (&Layout, sizeof (Layout));

  if (UseGop) {
    ElishMenuRenderDynamic (&Fb, ItemCount, LabelPtrs, Selected, Countdown ? 1000U : 0U, &Layout);
    ElishPresentMenu (Gop, &Fb, &Native, UseBltOnly, NULL);
  } else if (gST != NULL && gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
    Print (L"\r\n  Xiaomi Pad 5 Pro\r\n\r\n");
    for (UINT32 I = 0U; I < ItemCount; I++) {
      ElishPrintMenuItem (Items[I].Label, I == Selected);
    }
  }

  for (;;) {
    EFI_INPUT_KEY Key;
    if (ElishPollKey (&Key)) {
      BOOLEAN NeedRedraw = FALSE;
      if (Countdown) {
        Countdown  = FALSE;
        NeedRedraw = TRUE;
      }
      if (Key.ScanCode == SCAN_UP) {
        Selected   = (Selected == 0U) ? (ItemCount - 1U) : (Selected - 1U);
        NeedRedraw = TRUE;
      } else if (Key.ScanCode == SCAN_DOWN) {
        Selected   = (Selected + 1U) % ItemCount;
        NeedRedraw = TRUE;
      } else if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN || Key.UnicodeChar == L'\n') {
        goto chosen;
      }

      if (NeedRedraw) {
        if (UseGop) {
          ElishMenuRenderCards (&Fb, &Layout, Selected, 0U);
          ElishPresentMenu (Gop, &Fb, &Native, UseBltOnly, &Layout.CardsBounds);
        } else if (gST != NULL && gST->ConOut != NULL) {
          gST->ConOut->ClearScreen (gST->ConOut);
          Print (L"\r\n  Xiaomi Pad 5 Pro\r\n\r\n");
          for (UINT32 I = 0U; I < ItemCount; I++) {
            ElishPrintMenuItem (Items[I].Label, I == Selected);
          }
        }
      }
    }

    gBS->Stall (50000);

    if (Countdown) {
      ElapsedSlices++;
      if (ElapsedSlices >= TotalSlices) {
        goto chosen;
      }
      if (UseGop && ((ElapsedSlices & 1U) == 0U)) {
        UINT32 ProgPermille = ((TotalSlices - ElapsedSlices) * 1000U) / TotalSlices;
        ELISH_RECT HairDirty;
        ElishMenuUpdateHairline (&Fb, &Layout, Selected, ProgPermille, &HairDirty);
        ElishPresentMenu (Gop, &Fb, &Native, UseBltOnly, &HairDirty);
      }
    }
  }

chosen:
  if (NativeBltBuf != NULL) { FreePool (NativeBltBuf); }
  if (BltBuf != NULL) {
    FreePool (BltBuf);
    BltBuf = NULL;
  }

  ElishClearScreenToBlack (Gop);
  return Selected;
}

STATIC VOID
ElishTryBootFromAllFs (VOID)
{
  EFI_STATUS Status;
  UINTN HandleCount = 0;
  EFI_HANDLE *Handles = NULL;
  // Stock Qualcomm UFSDxe has no EDKII UFS HC protocol.
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount, &Handles))) {
    for (UINTN I = 0; I < HandleCount; I++) { gBS->ConnectController (Handles[I], NULL, NULL, TRUE); }
    FreePool (Handles); Handles = NULL; HandleCount = 0;
  }
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  /* Dynamic OS discovery across all mounted FAT32 volumes + NVRAM + UFS boot slots */
  ELISH_BOOT_CFG Cfg;
  ElishInitBootCfg (&Cfg);

  ELISH_NVRAM_HINT NvHints[16];
  UINT32 NvHintCount = ElishLoadNvramBootHints (NvHints, 16U);

  ELISH_MENU_ITEM Items[ELISH_MENU_MAX_ITEMS];
  UINT32 ItemCount = 0U;
  /* Reserve the slot switch and maintenance entries; the remaining slots hold discovered EFI systems. */
  ELISH_SLOT SwitchTarget = ElishSlotNone;
  UINT32 OtherOsVersion = 0U;
  ElishProbeSwitchSlot (&SwitchTarget, &OtherOsVersion);
  BOOLEAN HasSlotSwitch = (SwitchTarget != ElishSlotNone);
  UINT32  MaxEfiItems = ELISH_MENU_MAX_ITEMS - (HasSlotSwitch ? 5U : 4U);

  BOOLEAN HasWin11 = FALSE;
  BOOLEAN HasWinPe = FALSE;
  BOOLEAN HasOtherEfi = FALSE;
  EFI_HANDLE WinPeHandle = NULL;
  UINT32     WinPeFsIdx  = 0U;
  CHAR8      BlsSystemdTitle[ELISH_MENU_LABEL_MAX];
  BlsSystemdTitle[0] = '\0';

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
  if (!EFI_ERROR (Status) && Handles != NULL && HandleCount > 0) {
    /* Pass A: Read optional \elish-boot.cfg + \loader\entries\*.conf across volumes */
    UINT8 *Scratch = AllocatePool (65536);
    if (Scratch != NULL) {
      for (UINTN I = 0; I < HandleCount; I++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
        EFI_FILE_PROTOCOL *Root = NULL;
        if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) { continue; }
        if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) { continue; }

        UINTN CfgSz = ElishReadSmallFile (Root, L"\\elish-boot.cfg", Scratch, 4096);
        if (CfgSz > 0) {
          ElishParseBootCfg ((CONST CHAR8 *)Scratch, CfgSz, &Cfg);
        }

        /* Scan Boot Loader Specification \loader\entries\*.conf */
        EFI_FILE_PROTOCOL *EntDir = NULL;
        if (!EFI_ERROR (Root->Open (Root, &EntDir, L"\\loader\\entries", EFI_FILE_MODE_READ, 0))) {
          UINT8 *InfoBuf = AllocatePool (512);
          if (InfoBuf != NULL) {
            for (UINT32 G = 0; G < 32U; G++) {
              UINTN Sz = 512;
              if (EFI_ERROR (EntDir->Read (EntDir, &Sz, InfoBuf)) || Sz == 0) { break; }
              EFI_FILE_INFO *Info = (EFI_FILE_INFO *)InfoBuf;
              if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) { continue; }
              CHAR8 FName[64];
              ElishUtf16ToAscii (Info->FileName, FName, sizeof (FName));
              if (!ElishStrEndsWithCase (FName, ".conf")) { continue; }
              CHAR16 ConfPath[128];
              UnicodeSPrint (ConfPath, sizeof (ConfPath), L"\\loader\\entries\\%s", Info->FileName);
              UINTN ConfSz = ElishReadSmallFile (Root, ConfPath, Scratch, 4096);
              if (ConfSz > 0) {
                CHAR8 Title[ELISH_MENU_LABEL_MAX];
                CHAR8 EfiP[ELISH_CFG_PATH_CAP];
                ElishParseBlsEntryConf ((CONST CHAR8 *)Scratch, ConfSz, Title, sizeof (Title), EfiP, sizeof (EfiP));
                if (Title[0] != '\0' && EfiP[0] != '\0') {
                  CHAR16 EfiW[ELISH_CFG_PATH_CAP];
                  ElishAsciiToUtf16 (EfiP, EfiW, ELISH_CFG_PATH_CAP);
                  if (ElishFileExistsOnRoot (Root, EfiW)) {
                    ElishAddEfiEntry (Items, &ItemCount, MaxEfiItems, Handles[I], (UINT32)I, Title, EfiP);
                    HasOtherEfi = TRUE;
                  }
                } else if (Title[0] != '\0' && BlsSystemdTitle[0] == '\0') {
                  ElishStrCopy (BlsSystemdTitle, sizeof (BlsSystemdTitle), Title);
                }
              }
            }
            FreePool (InfoBuf);
          }
          EntDir->Close (EntDir);
        }
        Root->Close (Root);
      }

      /* Pass B: Add verified custom entries from \elish-boot.cfg */
      for (UINT32 C = 0; C < Cfg.CustomCount && ItemCount < MaxEfiItems; C++) {
        CHAR16 CustomW[ELISH_CFG_PATH_CAP];
        ElishAsciiToUtf16 (Cfg.Custom[C].EfiPath, CustomW, ELISH_CFG_PATH_CAP);
        for (UINTN I = 0; I < HandleCount; I++) {
          EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
          EFI_FILE_PROTOCOL *Root = NULL;
          if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) { continue; }
          if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) { continue; }
          BOOLEAN Exists = ElishFileExistsOnRoot (Root, CustomW);
          Root->Close (Root);
          if (Exists) {
            ElishAddEfiEntry (Items, &ItemCount, MaxEfiItems, Handles[I], (UINT32)I, Cfg.Custom[C].Label, Cfg.Custom[C].EfiPath);
            HasOtherEfi = TRUE;
            break;
          }
        }
      }

      /* Pass C: Dynamically enumerate \EFI\<Vendor>\ on every mounted FAT32 volume
       * (Windows first so default index 0 stays natural, then every other OS vendor dynamically) */
      for (UINTN I = 0; I < HandleCount; I++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
        EFI_FILE_PROTOCOL *Root = NULL;
        if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) { continue; }
        if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) { continue; }

        if (ElishFileExistsOnRoot (Root, L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi")) {
          HasWin11 = TRUE;
          CHAR8 WinLbl[ELISH_MENU_LABEL_MAX];
          WinLbl[0] = '\0';
          if (Cfg.WindowsLabel[0] != '\0') {
            ElishStrCopy (WinLbl, sizeof (WinLbl), Cfg.WindowsLabel);
          } else {
            CONST CHAR8 *Nv = ElishFindNvramLabelForPath (NvHints, NvHintCount, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
            if (Nv != NULL && Nv[0] != '\0') {
              ElishStrCopy (WinLbl, sizeof (WinLbl), Nv);
            } else {
              UINTN BcdSz = ElishReadSmallFile (Root, L"\\EFI\\Microsoft\\Boot\\BCD", Scratch, 65536);
              if (BcdSz == 0 || !ElishExtractBcdWindowsLabel (Scratch, BcdSz, WinLbl, sizeof (WinLbl))) {
                ElishStrCopy (WinLbl, sizeof (WinLbl), "Windows");
              }
            }
          }
          ElishAddEfiEntry (Items, &ItemCount, MaxEfiItems, Handles[I], (UINT32)I, WinLbl, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
        }

        if (!HasWinPe && ElishFileExistsOnRoot (Root, L"\\EFI\\Boot\\bootaa64.efi")) {
          HasWinPe    = TRUE;
          WinPeHandle = Handles[I];
          WinPeFsIdx  = (UINT32)I;
        }
        Root->Close (Root);
      }

      /* Pass D: Dynamically scan ALL remaining \EFI\<DirName>\ subdirectories */
      for (UINTN I = 0; I < HandleCount && ItemCount < MaxEfiItems; I++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
        EFI_FILE_PROTOCOL *Root = NULL;
        EFI_FILE_PROTOCOL *EfiDir = NULL;
        if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) { continue; }
        if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) { continue; }
        if (!EFI_ERROR (Root->Open (Root, &EfiDir, L"\\EFI", EFI_FILE_MODE_READ, 0))) {
          UINT8 *InfoBuf = AllocatePool (512);
          if (InfoBuf != NULL) {
            for (UINT32 G = 0; G < 64U && ItemCount < MaxEfiItems; G++) {
              UINTN Sz = 512;
              if (EFI_ERROR (EfiDir->Read (EfiDir, &Sz, InfoBuf)) || Sz == 0) { break; }
              EFI_FILE_INFO *Info = (EFI_FILE_INFO *)InfoBuf;
              if ((Info->Attribute & EFI_FILE_DIRECTORY) == 0) { continue; }
              CHAR8 DirName[48];
              ElishUtf16ToAscii (Info->FileName, DirName, sizeof (DirName));
              if (DirName[0] == '.' || ElishStrCaseEq (DirName, "Microsoft") || ElishStrCaseEq (DirName, "Boot")) {
                continue;
              }
              CHAR16 SubPathW[96];
              UnicodeSPrint (SubPathW, sizeof (SubPathW), L"\\EFI\\%s", Info->FileName);
              EFI_FILE_PROTOCOL *SubDir = NULL;
              if (!EFI_ERROR (Root->Open (Root, &SubDir, SubPathW, EFI_FILE_MODE_READ, 0))) {
                CHAR8 BinName[64];
                if (ElishFindBestEfiInDir (SubDir, BinName, sizeof (BinName))) {
                  CHAR8 FullPathA[ELISH_CFG_PATH_CAP];
                  AsciiSPrint (FullPathA, sizeof (FullPathA), "\\EFI\\%a\\%a", DirName, BinName);
                  CHAR8 Lbl[ELISH_MENU_LABEL_MAX];
                  CONST CHAR8 *Nv = ElishFindNvramLabelForPath (NvHints, NvHintCount, FullPathA);
                  if (Nv != NULL && Nv[0] != '\0') {
                    ElishStrCopy (Lbl, sizeof (Lbl), Nv);
                  } else if (ElishStrCaseEq (DirName, "systemd") && BlsSystemdTitle[0] != '\0') {
                    ElishStrCopy (Lbl, sizeof (Lbl), BlsSystemdTitle);
                  } else {
                    ElishFormatVendorLabel (DirName, Lbl, sizeof (Lbl));
                  }
                  ElishAddEfiEntry (Items, &ItemCount, MaxEfiItems, Handles[I], (UINT32)I, Lbl, FullPathA);
                  HasOtherEfi = TRUE;
                }
                SubDir->Close (SubDir);
              }
            }
            FreePool (InfoBuf);
          }
          EfiDir->Close (EfiDir);
        }
        /* Standalone GRUB inside \EFI\Boot\grubaa64.efi if not already covered */
        if (ItemCount < MaxEfiItems && ElishFileExistsOnRoot (Root, L"\\EFI\\Boot\\grubaa64.efi")) {
          CONST CHAR8 *Nv = ElishFindNvramLabelForPath (NvHints, NvHintCount, "\\EFI\\Boot\\grubaa64.efi");
          ElishAddEfiEntry (Items, &ItemCount, MaxEfiItems, Handles[I], (UINT32)I, (Nv != NULL) ? Nv : "Linux", "\\EFI\\Boot\\grubaa64.efi");
          HasOtherEfi = TRUE;
        }
        Root->Close (Root);
      }

      /* Pass E: If no Windows 11 loader exists but WinPE / EFI fallback exists, add it */
      if (!HasWin11 && HasWinPe && WinPeHandle != NULL && ItemCount < MaxEfiItems) {
        CHAR8 FallbackLbl[ELISH_MENU_LABEL_MAX];
        ElishStrCopy (FallbackLbl, sizeof (FallbackLbl), "Windows PE");
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
        EFI_FILE_PROTOCOL *Root = NULL;
        if (!EFI_ERROR (gBS->HandleProtocol (WinPeHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) &&
            !EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
          if (!ElishFileExistsOnRoot (Root, L"\\sources\\boot.wim")) {
            ElishStrCopy (FallbackLbl, sizeof (FallbackLbl), "EFI Fallback");
          }
          Root->Close (Root);
        }
        ElishAddEfiEntry (Items, &ItemCount, MaxEfiItems, WinPeHandle, WinPeFsIdx, FallbackLbl, "\\EFI\\Boot\\bootaa64.efi");
      }

      FreePool (Scratch);
    }
  }

  /* Slot switching is offered only for a validated opposite Android boot image. */
  if (HasSlotSwitch && ItemCount < ELISH_MENU_MAX_ITEMS) {
    ELISH_MENU_ITEM *It = &Items[ItemCount++];
    ZeroMem (It, sizeof (*It));
    It->Action = ElishActionSwitchSlot;
    if (Cfg.SlotLabel[0] != '\0') {
      ElishCopyLabel (It->Label, sizeof (It->Label), Cfg.SlotLabel);
    } else {
      ElishCopyLabel (It->Label, sizeof (It->Label), "Switch Slot");
    }
  }

  /* Fastboot writes and verifies the native PON reboot reason before PSCI reset. */
  if (ItemCount < ELISH_MENU_MAX_ITEMS) {
    ELISH_MENU_ITEM *It = &Items[ItemCount++];
    ZeroMem (It, sizeof (*It));
    It->Action = ElishActionFastboot;
    ElishCopyLabel (It->Label, sizeof (It->Label), (Cfg.FastbootLabel[0] != '\0') ? Cfg.FastbootLabel : "Fastboot");
  }


  if (ItemCount + 3U <= ELISH_MENU_MAX_ITEMS) {
    ZeroMem (&Items[ItemCount], 3U * sizeof (Items[0]));
    Items[ItemCount].Action = ElishActionMassStorage;
    ElishCopyLabel (Items[ItemCount++].Label, ELISH_MENU_LABEL_MAX, "USB Mass Storage");
    Items[ItemCount].Action = ElishActionFirmware;
    ElishCopyLabel (Items[ItemCount++].Label, ELISH_MENU_LABEL_MAX, "UEFI Boot Manager");
    Items[ItemCount].Action = ElishActionShutdown;
    ElishCopyLabel (Items[ItemCount++].Label, ELISH_MENU_LABEL_MAX, "Shutdown");
  }
  // Stable insertion sort: Windows 11, Linux, slot switch, other EFI, maintenance, shutdown.
  for (UINT32 I = 1; I < ItemCount; I++) {
    ELISH_MENU_ITEM Temp = Items[I];
    UINT32 Rank = ElishEntryRank (Temp.Action, Temp.EfiPathAscii);
    UINT32 J = I;
    while (J > 0 && ElishEntryRank (Items[J-1].Action, Items[J-1].EfiPathAscii) > Rank) {
      Items[J] = Items[J-1]; J--;
    }
    Items[J] = Temp;
  }
  for (UINT32 I = 0; I < ItemCount; I++) {
    CONST CHAR8 *Fixed = ElishFixedEntryLabel (Items[I].Action, Items[I].EfiPathAscii);
    if (Fixed != NULL) { ElishCopyLabel (Items[I].Label, sizeof (Items[I].Label), Fixed); }
  }
  UINT32 DefaultIdx = 0U;
  BOOLEAN ExplicitDefault = FALSE;
  for (UINT32 I = 0; I < ItemCount; I++) {
    if (ElishStrCaseEq (Items[I].EfiPathAscii, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi")) { DefaultIdx = I; break; }
  }
  if (Cfg.DefaultMatch[0] != '\0') {
    for (UINT32 I = 0; I < ItemCount; I++) {
      if (ElishStrCaseContains (Items[I].Label, Cfg.DefaultMatch) ||
          (Items[I].Action == ElishActionSwitchSlot &&
           (ElishStrCaseEq (Cfg.DefaultMatch, "Android") || ElishStrCaseEq (Cfg.DefaultMatch, "Switch Slot"))) ||
          (Items[I].Action == ElishActionFastboot && ElishStrCaseEq (Cfg.DefaultMatch, "Fastboot")) ||
          (Items[I].Action == ElishActionMassStorage && ElishStrCaseEq (Cfg.DefaultMatch, "USB Mass Storage")) ||
          (Items[I].Action == ElishActionFirmware && ElishStrCaseEq (Cfg.DefaultMatch, "UEFI Boot Manager")) ||
          (Items[I].Action == ElishActionShutdown && ElishStrCaseEq (Cfg.DefaultMatch, "Shutdown"))) {
        DefaultIdx = I; ExplicitDefault = TRUE; break;
      }
    }
  }
  (VOID)HasOtherEfi;
  if (Handles != NULL) { FreePool (Handles); Handles = NULL; }
  // Never automatically enter a maintenance/reset entry with no EFI system present.
  UINT32 Timeout = (Items[DefaultIdx].Action == ElishActionEfi || ExplicitDefault) ? Cfg.TimeoutSec : 0U;
  for (;;) {
    UINT32 Index = ElishShowDynamicBootMenu (Items, ItemCount, DefaultIdx, Timeout, FALSE);
    ELISH_MENU_ITEM *Chosen = &Items[Index];
    Timeout = 0; DefaultIdx = Index;
    if (Chosen->Action == ElishActionFirmware) {
      EFI_BOOT_MANAGER_LOAD_OPTION Menu;
      Status = EfiBootManagerGetBootManagerMenu (&Menu);
      if (!EFI_ERROR (Status)) {
        EfiBootManagerBoot (&Menu);
        EfiBootManagerFreeLoadOption (&Menu);
        Status = EFI_SUCCESS;
      }
    }
    else if (Chosen->Action == ElishActionShutdown) { Status = ElishShutdown (); }
    else if (Chosen->Action == ElishActionFastboot) { Status = ElishReboot (TRUE); }
    else if (Chosen->Action == ElishActionSwitchSlot) { Status = ElishSwitchBootSlot (SwitchTarget); }
    else if (Chosen->Action == ElishActionMassStorage) {
      Status = ElishStartMassStorage ();
    } else {
      Status = ElishStartEfi (Chosen->FsHandle, Chosen->EfiPath);
    }
    Print (L"\r\n  Boot returned: %r. Returning to menu...\r\n", Status);
    gBS->Stall (2000000);
  }
}
