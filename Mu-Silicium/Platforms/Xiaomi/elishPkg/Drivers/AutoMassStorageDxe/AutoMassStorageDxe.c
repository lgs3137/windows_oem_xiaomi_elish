/** On-demand USB mass storage for elish. The legacy path is kept for overlay compatibility.
    Enter only from the Mass Storage Mode boot option, at TPL_APPLICATION.
    SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/BlockIo.h>
#include <Protocol/EFIUsbMsd.h>

STATIC VOID
Screen (IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop, IN BOOLEAN Error,
        IN CONST CHAR8 *Title, IN CONST CHAR8 *Detail)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Bg = { 28, 108, 0, 0 };
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Fg = { 255, 255, 255, 0 };
  UINTN W = Gop->Mode->Info->HorizontalResolution;
  UINTN H = Gop->Mode->Info->VerticalResolution;
  if (Error) {
    Bg.Red = 156;
    Bg.Green = 20;
  }
  Gop->Blt (Gop, &Bg, EfiBltVideoFill, 0, 0, 0, 0, W, H, 0);
  AsciiPrintXY (40, H / 3, &Fg, &Bg, "%a", Title);
  AsciiPrintXY (40, H / 3 + 40, &Fg, &Bg, "%a", Detail);
}

STATIC BOOLEAN
ExitPressed (VOID)
{
  EFI_INPUT_KEY Key;
  return !EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key)) &&
         (Key.ScanCode == SCAN_UP || Key.ScanCode == SCAN_ESC);
}

STATIC EFI_STATUS
ShowFailure (IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop, IN CONST CHAR8 *Step, IN EFI_STATUS Status)
{
  CHAR8 Line[128];
  UINTN I;
  AsciiSPrint (Line, sizeof (Line), "MSC %a failed  %r  (0x%016lx)", Step, Status, (UINT64)Status);
  Screen (Gop, TRUE, Line, "Volume Up to return, or wait 20 seconds");
  for (I = 0; I < 200 && !ExitPressed (); I++) {
    gBS->Stall (100000);
  }
  return Status;
}

EFI_STATUS
EFIAPI
ElishMassStorageEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status, StopStatus, FlushStatus, ReleaseStatus;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  EFI_USB_MSD_PROTOCOL *Msd;
  EFI_BLOCK_IO_PROTOCOL *Disk;
  EFI_HANDLE Handle;
  EFI_DEVICE_PATH_PROTOCOL *Path;
  struct {
    VENDOR_DEVICE_PATH Vendor;
    EFI_DEVICE_PATH_PROTOCOL End;
  } Lu = { 0 };

  if (gST->ConIn == NULL) {
    return EFI_NOT_READY;
  }
  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = gBS->LocateProtocol (&gEfiUsbMsdProtocolGuid, NULL, (VOID **)&Msd);
  if (EFI_ERROR (Status)) {
    return ShowFailure (Gop, "UsbMsd protocol", Status);
  }
  Lu.Vendor.Header.Type = HARDWARE_DEVICE_PATH;
  Lu.Vendor.Header.SubType = HW_VENDOR_DP;
  SetDevicePathNodeLength (&Lu.Vendor.Header, sizeof (Lu.Vendor));
  CopyGuid (&Lu.Vendor.Guid, &gEfiUfsLU0Guid);
  SetDevicePathEndNode (&Lu.End);
  Path = &Lu.Vendor.Header;
  Status = gBS->LocateDevicePath (&gEfiBlockIoProtocolGuid, &Path, &Handle);
  if (!EFI_ERROR (Status) && !IsDevicePathEnd (Path)) {
    Status = EFI_NOT_FOUND;
  }
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&Disk);
  }
  if (EFI_ERROR (Status)) {
    return ShowFailure (Gop, "UFS LU0", Status);
  }
  if (Disk->Media == NULL || !Disk->Media->MediaPresent || Disk->Media->LogicalPartition) {
    return ShowFailure (Gop, "LU0 media", EFI_NO_MEDIA);
  }
  Status = gBS->SetWatchdogTimer (0, 0, 0, NULL);
  if (EFI_ERROR (Status)) {
    return ShowFailure (Gop, "watchdog", Status);
  }
  Status = Msd->AssignBlkIoHandle (Msd, Disk, 0);
  if (EFI_ERROR (Status)) {
    return ShowFailure (Gop, "AssignBlkIoHandle", Status);
  }
  Screen (Gop, FALSE, "Starting USB device on UFS LU0", "Connect a USB data cable to the host");
  Status = Msd->StartDevice (Msd);
  if (EFI_ERROR (Status)) {
    Msd->AssignBlkIoHandle (Msd, NULL, 0);
    return ShowFailure (Gop, "StartDevice", Status);
  }
  Screen (Gop, FALSE, "USB mass storage started  /  UFS LU0",
          "Eject the disk on the host, then press Volume Up to reboot");
  while (!ExitPressed ()) {
    Status = Msd->EventHandler (Msd);
    if (EFI_ERROR (Status) && Status != EFI_NOT_READY) {
      break;
    }
  }
  StopStatus = Msd->StopDevice (Msd);
  if (EFI_ERROR (StopStatus)) {
    ShowFailure (Gop, "StopDevice", StopStatus);
  } else {
    FlushStatus = Disk->FlushBlocks (Disk);
    ReleaseStatus = Msd->AssignBlkIoHandle (Msd, NULL, 0);
    if (EFI_ERROR (FlushStatus)) {
      ShowFailure (Gop, "FlushBlocks", FlushStatus);
    } else if (EFI_ERROR (ReleaseStatus)) {
      ShowFailure (Gop, "release LU0", ReleaseStatus);
    } else if (EFI_ERROR (Status) && Status != EFI_NOT_READY) {
      ShowFailure (Gop, "EventHandler", Status);
    }
  }
  // A host may have changed the partition table. Never resume with stale handles.
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_DEVICE_ERROR;
}
