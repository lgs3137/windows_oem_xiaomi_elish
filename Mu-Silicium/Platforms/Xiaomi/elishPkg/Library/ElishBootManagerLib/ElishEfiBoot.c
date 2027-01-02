// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include "../../Include/ElishBootGuard.h"
#include "ElishEfiBoot.h"
#include "ElishBootStorage.h"

EFI_STATUS ElishStartEfi (EFI_HANDLE Fs, CHAR16 *Path)
{
  EFI_DEVICE_PATH_PROTOCOL *Dp = FileDevicePath (Fs, Path);
  if (Dp == NULL) { return EFI_OUT_OF_RESOURCES; }
  EFI_BOOT_MANAGER_LOAD_OPTION Temporary;
  EFI_BOOT_MANAGER_LOAD_OPTION *Options, *Chosen = NULL;
  UINTN Count = 0;
  Options = EfiBootManagerGetLoadOptions (&Count, LoadOptionTypeBoot);
  // Reuse an exact existing option so its OptionalData reaches Windows/Linux.
  for (UINTN I = 0; Options != NULL && I < Count; I++) {
    if (Options[I].FilePath != NULL &&
        GetDevicePathSize (Options[I].FilePath) == GetDevicePathSize (Dp) &&
        CompareMem (Options[I].FilePath, Dp, GetDevicePathSize (Dp)) == 0) {
      Chosen = &Options[I]; break;
    }
  }
  EFI_STATUS Status = EFI_SUCCESS;
  if (Chosen == NULL) {
    Status = EfiBootManagerInitializeLoadOption (&Temporary, LoadOptionNumberUnassigned,
               LoadOptionTypeBoot, LOAD_OPTION_ACTIVE, L"Elish EFI boot", Dp, NULL, 0);
    if (!EFI_ERROR (Status)) { Chosen = &Temporary; }
  }
  if (!EFI_ERROR (Status)) {
    // Keep the normal A/B boot-success refresh, but a disk-layout limitation
    // must not prevent an otherwise valid EFI boot (the stock menu permits it).
    EFI_STATUS SlotStatus = ElishRefreshUefiSlot ();
    if (EFI_ERROR (SlotStatus)) {
      Print (L"\r\n  UEFI slot refresh: %r; continuing EFI boot.\r\n", SlotStatus);
    }
    ELISH_BOOT_GUARD_PROTOCOL *Guard = NULL;
    BOOLEAN Armed = FALSE;
    EFI_STATUS GuardStatus = gBS->LocateProtocol (&gElishBootGuardProtocolGuid, NULL, (VOID **)&Guard);
    if (!EFI_ERROR (GuardStatus) && Guard != NULL) {
      GuardStatus = Guard->Arm (Guard, 180);
      Armed = !EFI_ERROR (GuardStatus);
    }
    if (EFI_ERROR (GuardStatus)) {
      Print (L"\r\n  BootGuard: %r; continuing EFI boot.\r\n", GuardStatus);
    }
    // Same path as the stock Mu menu: BootCurrent, PreReadyToBoot/ReadyToBoot,
    // loader OptionalData, ParentHandle and the standard 300-second watchdog.
    // EFI boot must not be blocked by Android slot recognition/refresh errors.
    EfiBootManagerBoot (Chosen);
    Status = Chosen->Status;
    if (Armed) { (VOID)Guard->Disarm (Guard); }
    if (Chosen == &Temporary) { EfiBootManagerFreeLoadOption (&Temporary); }
  }
  if (Options != NULL) { EfiBootManagerFreeLoadOptions (Options, Count); }
  FreePool (Dp);
  return Status;
}
