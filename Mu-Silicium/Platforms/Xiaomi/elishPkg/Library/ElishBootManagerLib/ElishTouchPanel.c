// Capture LCD_ID before Windows takes ownership of TLMM. Never touch DSI or TP reset.
#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include "../../Include/ElishTouchPanel.h"

// ABI and configuration words verified against the original elish DisplayDxe:
// GetPanelId @ RVA 0xb31c, GPIO sampling @ 0xbfc8; TLMM GUID @ 0x3e2a8.
typedef EFI_STATUS (EFIAPI *ELISH_TLMM_CONFIG)(UINT32 Config, UINT32 Enable);
typedef EFI_STATUS (EFIAPI *ELISH_TLMM_IN)(UINT32 Config, UINT32 *Value);
typedef struct {
  UINT64 Revision;
  ELISH_TLMM_CONFIG ConfigGpio;
  VOID *ConfigGpioGroup;
  ELISH_TLMM_IN GpioIn;
} ELISH_TLMM;
STATIC EFI_GUID mTlmmGuid = {0xad9aec18,0x7bf0,0x4809,{0x9e,0x96,0x30,0x12,0x30,0x9f,0x3d,0xf7}};
STATIC EFI_GUID mPanelGuid = ELISH_TOUCH_PANEL_GUID;

STATIC EFI_STATUS Sample(ELISH_TLMM *Tlmm, UINT32 Config, UINT32 *Value)
{
  EFI_STATUS Status;
  UINT32 Current, First = 2, I;
  Status = Tlmm->ConfigGpio(Config, 1);
  if (EFI_ERROR(Status)) return Status;
  gBS->Stall(3000);
  for (I = 0; I < 3; I++) {
    Current = 2;
    Status = Tlmm->GpioIn(Config, &Current);
    if (EFI_ERROR(Status)) return Status;
    if (Current > 1 || (I && Current != First)) return EFI_DEVICE_ERROR;
    First = Current;
    gBS->Stall(1000);
  }
  *Value = First;
  return EFI_SUCCESS;
}

VOID ElishPublishTouchPanel(VOID)
{
  ELISH_TLMM *Tlmm;
  ELISH_TOUCH_PANEL Panel = {1, sizeof(ELISH_TOUCH_PANEL), 0, 38, 2, 2};
  EFI_STATUS Status, Restore;
  UINT32 Pin = 38u << 4;
  Status = gBS->LocateProtocol(&mTlmmGuid, NULL, (VOID **)&Tlmm);
  if (!EFI_ERROR(Status)) {
    Status = Sample(Tlmm, 0x20078000u | Pin, &Panel.PullUp);
    if (!EFI_ERROR(Status)) Status = Sample(Tlmm, 0x20068000u | Pin, &Panel.PullDown);
    // Match the native final GPIO-input/no-pull configuration on every exit.
    Restore = Tlmm->ConfigGpio(0x20000000u | Pin, 1);
    if (!EFI_ERROR(Status) && !EFI_ERROR(Restore))
      Panel.Vendor = ElishPanelFromSamples(Panel.PullUp, Panel.PullDown);
  }
  // Volatile, refreshed every boot, including unknown results: no stale panel ID.
  Status = gRT->SetVariable(L"ElishTouchPanel", &mPanelGuid,
             EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
             sizeof(Panel), &Panel);
  DEBUG((DEBUG_INFO, "Elish LCD_ID: up=%u down=%u vendor=%u handoff=%r\n",
         Panel.PullUp, Panel.PullDown, Panel.Vendor, Status));
}
