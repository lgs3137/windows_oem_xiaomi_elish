// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/EFIPmicPon.h>
#include "ElishBootStorage.h"

#define ELISH_REASON_MASK 0xFEU
#define ELISH_REASON_BOOTLOADER (2U << 1)

STATIC EFI_STATUS WriteReason (EFI_QCOM_PMIC_PON_PROTOCOL *Pon, UINT8 Reason)
{
  UINT8 ReadBack = 0;
  EFI_STATUS Status = Pon->SetSpareReg (0, EFI_PM_PON_SOFT_SPARE, Reason, ELISH_REASON_MASK);
  if (EFI_ERROR (Status)) { return Status; }
  Status = Pon->GetSpareReg (0, EFI_PM_PON_SOFT_SPARE, &ReadBack);
  if (!EFI_ERROR (Status) && (ReadBack & ELISH_REASON_MASK) != (Reason & ELISH_REASON_MASK)) {
    Status = EFI_DEVICE_ERROR;
  }
  return Status;
}

EFI_STATUS ElishReboot (BOOLEAN Fastboot)
{
  if (!Fastboot) {
    gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    return EFI_DEVICE_ERROR;
  }
  // The elish build links ArmPsciResetSystemLib. It ignores ResetData; the
  // Qualcomm RESET_PARAM string therefore cannot select fastboot here.
  // Native PmicDxeLa exposes this PON protocol; SOFT_SPARE is SID0:0x088f.
  // Set the Android bootloader reason (2) in bits 7:1, preserving bit 0.
  EFI_QCOM_PMIC_PON_PROTOCOL *Pon = NULL;
  EFI_STATUS Status = gBS->LocateProtocol (&gQcomPmicPonProtocolGuid, NULL, (VOID **)&Pon);
  if (EFI_ERROR (Status)) { return Status; }
  if (Pon == NULL || Pon->Revision < PMIC_PON_REVISION ||
      Pon->GetSpareReg == NULL || Pon->SetSpareReg == NULL) { return EFI_UNSUPPORTED; }
  UINT8 OldReason = 0;
  Status = Pon->GetSpareReg (0, EFI_PM_PON_SOFT_SPARE, &OldReason);
  if (EFI_ERROR (Status)) { return Status; }
  Status = WriteReason (Pon, ELISH_REASON_BOOTLOADER);
  if (!EFI_ERROR (Status)) {
    gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    Status = EFI_DEVICE_ERROR;
  }
  // A failed write can still have changed the PMIC. Restore on any failure
  // or unexpected reset return; never silently fall back to a normal reboot.
  if (EFI_ERROR (WriteReason (Pon, OldReason))) { return EFI_DEVICE_ERROR; }
  return Status;
}

EFI_STATUS ElishShutdown (VOID)
{
  // ArmPsciResetSystemLib maps this to PSCI SYSTEM_OFF, not SYSTEM_RESET.
  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
  return EFI_DEVICE_ERROR;
}
