// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250 elish uses the UEFI event watchdog. Firmware timer processing stops for
// the OS after ExitBootServices; no PMIC or BCB latch is installed.
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Guid/EventGroup.h>
#include "../../Include/ElishBootGuard.h"

STATIC BOOLEAN mExited;
STATIC EFI_EVENT mExitEvent;

STATIC EFI_STATUS EFIAPI Arm (ELISH_BOOT_GUARD_PROTOCOL *This, UINTN Seconds)
{
  (VOID)This;
  if (mExited || Seconds < 30 || Seconds > 900) { return EFI_INVALID_PARAMETER; }
  return gBS->SetWatchdogTimer (Seconds, 0x10000, 0, NULL);
}

STATIC EFI_STATUS EFIAPI Disarm (ELISH_BOOT_GUARD_PROTOCOL *This)
{
  (VOID)This;
  if (mExited) { return EFI_UNSUPPORTED; }
  return gBS->SetWatchdogTimer (0, 0, 0, NULL);
}

STATIC VOID EFIAPI OnExitBootServices (EFI_EVENT Event, VOID *Context)
{
  (VOID)Event; (VOID)Context;
  // Do not invoke boot services, allocate memory, or write storage here.
  mExited = TRUE;
}

STATIC ELISH_BOOT_GUARD_PROTOCOL mGuard = { Arm, Disarm };

EFI_STATUS EFIAPI ElishBootGuardDxeEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  (VOID)SystemTable;
  EFI_STATUS Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                       OnExitBootServices, NULL, &gEfiEventExitBootServicesGuid, &mExitEvent);
  if (EFI_ERROR (Status)) { return Status; }
  Status = gBS->InstallProtocolInterface (&ImageHandle, &gElishBootGuardProtocolGuid,
                                        EFI_NATIVE_INTERFACE, &mGuard);
  if (EFI_ERROR (Status)) { gBS->CloseEvent (mExitEvent); }
  return Status;
}
