// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ELISH_BOOT_STORAGE_H
#define ELISH_BOOT_STORAGE_H
#include <Uefi.h>
#define ELISH_UEFI_TYPES 1
#include "ElishBootCore.h"
VOID ElishProbeSwitchSlot (ELISH_SLOT *Target, UINT32 *Version);
EFI_STATUS ElishSwitchBootSlot (ELISH_SLOT Target);
EFI_STATUS ElishRefreshUefiSlot (VOID);
EFI_STATUS ElishReboot (BOOLEAN Fastboot);
EFI_STATUS ElishShutdown (VOID);
EFI_STATUS ElishStartMassStorage (VOID);
#endif
