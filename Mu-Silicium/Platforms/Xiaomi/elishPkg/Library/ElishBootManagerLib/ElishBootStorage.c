// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <PiDxe.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/EFICardInfo.h>
#include <Protocol/FirmwareVolume2.h>
#include "ElishBootStorage.h"

#define SECTOR 4096U
#define MAX_DISKS 16U
#define MAX_ENTRIES (ELISH_GPT_MAX_ENTRIES * ELISH_GPT_ENTRY_SIZE)
#define SNAP_SIZE (2U * SECTOR + MAX_ENTRIES)

STATIC VOID *AllocateDiskBuffer (VOID) {
  return AllocateAlignedPages (EFI_SIZE_TO_PAGES (SNAP_SIZE), SECTOR);
}
STATIC VOID FreeDiskBuffer (VOID *Buffer) {
  FreeAlignedPages (Buffer, EFI_SIZE_TO_PAGES (SNAP_SIZE));
}

typedef struct {
  EFI_BLOCK_IO_PROTOCOL *Io;
  UINT32 MediaId, Count;
  UINTN Bytes;
  UINT64 EntriesLba, BackupLba, BackupEntriesLba;
  UINT8 *Old, *New;
  BOOLEAN Changed, Touched;
} ELISH_DISK;

STATIC VOID FreeDisk (ELISH_DISK *D)
{
  if (D->Old != NULL) { FreeDiskBuffer (D->Old); }
  if (D->New != NULL) { FreeDiskBuffer (D->New); }
  ZeroMem (D, sizeof (*D));
}

STATIC EFI_STATUS ReadDisk (EFI_HANDLE Handle, ELISH_DISK *D)
{
  ZeroMem (D, sizeof (*D));
  EFI_MEM_CARDINFO_PROTOCOL *Card = NULL;
  MEM_CARD_INFO Info;
  EFI_STATUS S = gBS->HandleProtocol (Handle, &gEfiMemCardInfoProtocolGuid, (VOID **)&Card);
  if (EFI_ERROR (S) || Card == NULL || Card->GetCardInfo == NULL) { return EFI_UNSUPPORTED; }
  ZeroMem (&Info, sizeof (Info));
  S = Card->GetCardInfo (Card, &Info);
  if (EFI_ERROR (S) || CompareMem (Info.card_type, "UFS", 3) != 0) { return EFI_UNSUPPORTED; }
  S = gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&D->Io);
  if (EFI_ERROR (S)) { return EFI_UNSUPPORTED; }
  EFI_BLOCK_IO_MEDIA *M = D->Io->Media;
  if (M == NULL || !M->MediaPresent || M->LogicalPartition || M->RemovableMedia ||
      M->BlockSize != SECTOR || M->IoAlign > SECTOR || M->LastBlock < 32) { return EFI_UNSUPPORTED; }
  if (M->ReadOnly) { return EFI_WRITE_PROTECTED; }
  D->MediaId = M->MediaId;
  D->Old = AllocateDiskBuffer ();
  D->New = AllocateDiskBuffer ();
  if (D->Old == NULL || D->New == NULL) { return EFI_OUT_OF_RESOURCES; }
  S = D->Io->ReadBlocks (D->Io, D->MediaId, 1, SECTOR, D->Old);
  if (EFI_ERROR (S)) { return S; }
  if (!ElishValidateGptPrimary (D->Old, NULL, NULL, &D->Count, &D->BackupLba, &D->EntriesLba)) { return EFI_VOLUME_CORRUPTED; }
  D->Bytes = ALIGN_VALUE ((UINTN)D->Count * 128U, SECTOR);
  UINT64 Blocks = D->Bytes / SECTOR;
  UINT64 First = ElishReadLe64 (D->Old + 40), Last = ElishReadLe64 (D->Old + 48);
  if (D->BackupLba != M->LastBlock || D->EntriesLba < 2 ||
      D->EntriesLba >= D->BackupLba || Blocks > D->BackupLba - D->EntriesLba ||
      First < D->EntriesLba + Blocks || Last < First || Last >= D->BackupLba) { return EFI_VOLUME_CORRUPTED; }
  S = D->Io->ReadBlocks (D->Io, D->MediaId, D->EntriesLba, D->Bytes, D->Old + 2U * SECTOR);
  if (EFI_ERROR (S)) { return S; }
  if (!ElishValidateGptPrimary (D->Old, D->Old + 2U * SECTOR, NULL, NULL, NULL, NULL)) { return EFI_VOLUME_CORRUPTED; }
  S = D->Io->ReadBlocks (D->Io, D->MediaId, D->BackupLba, SECTOR, D->Old + SECTOR);
  if (EFI_ERROR (S)) { return S; }
  if (!ElishValidateGptBackup (D->Old + SECTOR, D->BackupLba, D->EntriesLba, Blocks,
                              D->Count, &D->BackupEntriesLba) || Last >= D->BackupEntriesLba ||
      CompareMem (D->Old + 56, D->Old + SECTOR + 56, 16) != 0 ||
      CompareMem (D->Old + 40, D->Old + SECTOR + 40, 16) != 0 ||
      ElishReadLe32 (D->Old + 88) != ElishReadLe32 (D->Old + SECTOR + 88)) { return EFI_VOLUME_CORRUPTED; }
  S = D->Io->ReadBlocks (D->Io, D->MediaId, D->BackupEntriesLba, D->Bytes, D->New);
  if (EFI_ERROR (S)) { return S; }
  if (CompareMem (D->New, D->Old + 2U * SECTOR, D->Count * 128U) != 0) { return EFI_VOLUME_CORRUPTED; }
  CopyMem (D->New, D->Old, SNAP_SIZE);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS FindBoot (ELISH_DISK *D, ELISH_SLOT *Active,
                            ELISH_BOOTIMG_KIND *A, ELISH_BOOTIMG_KIND *B, UINT32 *Version)
{
  ELISH_GPT_BOOT_INFO Ba, Bb;
  if (!ElishFindBootAbEntries (D->Old + 2U * SECTOR, D->Count, &Ba, &Bb)) { return EFI_NOT_FOUND; }
  UINT64 First = ElishReadLe64 (D->Old + 40), Last = ElishReadLe64 (D->Old + 48);
  if (Ba.StartLba < First || Bb.StartLba < First || Ba.EndLba > Last || Bb.EndLba > Last ||
      Ba.EndLba <= Ba.StartLba || Bb.EndLba <= Bb.StartLba ||
      !(Ba.EndLba < Bb.StartLba || Bb.EndLba < Ba.StartLba)) { return EFI_VOLUME_CORRUPTED; }
  *Active = ElishDetectActiveSlot (Ba.Attributes, Bb.Attributes);
  *A = *B = ElishBootImgUnknown;
  UINT8 *Buffer = AllocateDiskBuffer ();
  if (Buffer == NULL) { return EFI_OUT_OF_RESOURCES; }
  ELISH_GPT_BOOT_INFO *Boots[] = { &Ba, &Bb };
  ELISH_BOOTIMG_KIND *Kinds[] = { A, B };
  EFI_STATUS S = EFI_SUCCESS;
  for (UINTN I = 0; I < 2; I++) {
    S = D->Io->ReadBlocks (D->Io, D->MediaId, Boots[I]->StartLba, 8192, Buffer);
    if (EFI_ERROR (S)) { break; }
    *Kinds[I] = ElishClassifyBootImage (Buffer, 8192, (Boots[I]->EndLba - Boots[I]->StartLba + 1) * SECTOR);
    if (*Kinds[I] == ElishBootImgAndroid && Version != NULL) {
      *Version = ElishReadLe32 (Buffer + (ElishReadLe32 (Buffer + 40) >= 3 ? 16 : 44));
    }
    if (*Kinds[I] == ElishBootImgUefi && ElishReadLe32 (Buffer + 16) == 5) {
      UINT32 Page = ElishReadLe32 (Buffer + 36);
      UINT64 Offset = Page + ALIGN_VALUE ((UINT64)ElishReadLe32 (Buffer + 8), Page);
      // Page is 2048 or 4096, so all five bytes are inside this one sector.
      S = D->Io->ReadBlocks (D->Io, D->MediaId,
             Boots[I]->StartLba + Offset / SECTOR, SECTOR, Buffer);
      if (EFI_ERROR (S)) { break; }
      if (CompareMem (Buffer + Offset % SECTOR, "dummy", 5) != 0) {
        *Kinds[I] = ElishBootImgUnknown;
      }
    }
  }
  FreeDiskBuffer (Buffer);
  return S;
}

VOID ElishProbeSwitchSlot (ELISH_SLOT *Target, UINT32 *Version)
{
  *Target = ElishSlotNone; *Version = 0;
  EFI_HANDLE *Handles = NULL; UINTN Count = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) { return; }
  for (UINTN I = 0; I < Count; I++) {
    ELISH_DISK D;
    if (!EFI_ERROR (ReadDisk (Handles[I], &D))) {
      ELISH_SLOT Active; ELISH_BOOTIMG_KIND A, B;
      if (!EFI_ERROR (FindBoot (&D, &Active, &A, &B, Version))) {
        if (Active == ElishSlotA && A == ElishBootImgUefi && B == ElishBootImgAndroid) { *Target = ElishSlotB; }
        if (Active == ElishSlotB && B == ElishBootImgUefi && A == ElishBootImgAndroid) { *Target = ElishSlotA; }
      }
    }
    FreeDisk (&D);
    if (*Target != ElishSlotNone) { break; }
  }
  FreePool (Handles);
}

STATIC EFI_STATUS WriteVerify (ELISH_DISK *D, UINT64 Lba, UINTN Bytes, UINT8 *Data, UINT8 *Verify)
{
  EFI_STATUS S = D->Io->WriteBlocks (D->Io, D->MediaId, Lba, Bytes, Data);
  if (!EFI_ERROR (S)) { S = D->Io->FlushBlocks (D->Io); }
  if (!EFI_ERROR (S)) { S = D->Io->ReadBlocks (D->Io, D->MediaId, Lba, Bytes, Verify); }
  if (!EFI_ERROR (S) && CompareMem (Data, Verify, Bytes) != 0) { S = EFI_DEVICE_ERROR; }
  return S;
}

STATIC EFI_STATUS WriteSnapshot (ELISH_DISK *D, UINT8 *Data, UINT8 *Verify)
{
  // Backup first: the previous primary remains usable until backup is durable.
  EFI_STATUS S = WriteVerify (D, D->BackupEntriesLba, D->Bytes, Data + 2U * SECTOR, Verify);
  if (!EFI_ERROR (S)) { S = WriteVerify (D, D->BackupLba, SECTOR, Data + SECTOR, Verify); }
  if (!EFI_ERROR (S)) { S = WriteVerify (D, D->EntriesLba, D->Bytes, Data + 2U * SECTOR, Verify); }
  if (!EFI_ERROR (S)) { S = WriteVerify (D, 1, SECTOR, Data, Verify); }
  return S;
}

STATIC EFI_STATUS UpdateSlots (BOOLEAN Switch, ELISH_SLOT Requested)
{
  EFI_HANDLE *Handles = NULL; UINTN Count = 0, Used = 0;
  EFI_STATUS S = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (S)) { return S; }
  ELISH_DISK *Disks = AllocateZeroPool (sizeof (*Disks) * MAX_DISKS);
  UINT8 *Verify = AllocateDiskBuffer ();
  ELISH_SLOT Active = ElishSlotNone;
  BOOLEAN FoundBoot = FALSE, XblA = FALSE, XblB = FALSE;
  EFI_MEM_CARDINFO_PROTOCOL *Card = NULL;
  UINT32 OldLu = 0, NewLu = 0;
  if (Disks == NULL || Verify == NULL) { S = EFI_OUT_OF_RESOURCES; goto Done; }
  // All validation/allocation happens before the first write.
  for (UINTN I = 0; I < Count; I++) {
    ELISH_DISK Temp;
    S = ReadDisk (Handles[I], &Temp);
    if (S == EFI_UNSUPPORTED) { FreeDisk (&Temp); continue; }
    if (EFI_ERROR (S)) { FreeDisk (&Temp); goto Done; }
    if (Used == MAX_DISKS) { FreeDisk (&Temp); S = EFI_OUT_OF_RESOURCES; goto Done; }
    Disks[Used++] = Temp;
    ELISH_DISK *D = &Disks[Used - 1];
    for (UINTN J = 0; J < D->Count; J++) {
      UINT8 *E = D->Old + 2U * SECTOR + J * 128U;
      if (ElishGptEntryNameEqualsAscii (E, "xbl_a")) { XblA = TRUE; }
      if (ElishGptEntryNameEqualsAscii (E, "xbl_b")) { XblB = TRUE; }
    }
    ELISH_BOOTIMG_KIND A, B; ELISH_SLOT Detected;
    EFI_STATUS BootStatus = FindBoot (D, &Detected, &A, &B, NULL);
    if (BootStatus == EFI_NOT_FOUND) { continue; }
    if (EFI_ERROR (BootStatus) || FoundBoot) { S = EFI_VOLUME_CORRUPTED; goto Done; }
    FoundBoot = TRUE; Active = Detected;
    if ((Active != ElishSlotA || A != ElishBootImgUefi) &&
        (Active != ElishSlotB || B != ElishBootImgUefi)) { S = EFI_UNSUPPORTED; goto Done; }
    if (Switch && ((Requested != ElishSlotA && Requested != ElishSlotB) || Requested == Active ||
        (Requested == ElishSlotA ? A : B) != ElishBootImgAndroid)) { S = EFI_UNSUPPORTED; goto Done; }
  }
  if (!FoundBoot || !XblA || !XblB) { S = EFI_NOT_FOUND; goto Done; }
  NewLu = (Requested == ElishSlotA) ? 1U : 2U;
  if (Switch) {
    FreePool (Handles); Handles = NULL; Count = 0;
    // Qualcomm's stock UFS driver exposes GetBootLU/SetBootLU, not EDKII UfsDeviceConfig.
    S = gBS->LocateHandleBuffer (ByProtocol, &gEfiMemCardInfoProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (S)) { goto Done; }
  }
  S = EFI_SUCCESS;
  if (Switch) {
    for (UINTN I = 0; I < Count; I++) {
      EFI_MEM_CARDINFO_PROTOCOL *C = NULL; MEM_CARD_INFO Info;
      if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiMemCardInfoProtocolGuid, (VOID **)&C)) ||
          C == NULL || C->Revision < EFI_MEM_CARD_INFO_PROTOCOL_REVISION ||
          C->GetCardInfo == NULL || C->GetBootLU == NULL || C->SetBootLU == NULL) { continue; }
      ZeroMem (&Info, sizeof (Info));
      if (EFI_ERROR (C->GetCardInfo (C, &Info)) || CompareMem (Info.card_type, "UFS", 3) != 0) { continue; }
      if (!EFI_ERROR (C->GetBootLU (C, &OldLu)) && (OldLu == 1 || OldLu == 2)) { Card = C; break; }
    }
    if (Card == NULL) { S = EFI_UNSUPPORTED; goto Done; }
  }
  for (UINTN I = 0; I < Used; I++) {
    ELISH_DISK *D = &Disks[I];
    if (Switch) { ElishSwitchGptLunSlotInPlace (D->New, D->New + 2U * SECTOR, D->Count, D->New + SECTOR, Requested); }
    else { ElishRefreshSlotGptLunInPlace (D->New, D->New + 2U * SECTOR, D->Count, D->New + SECTOR, Active); }
    D->Changed = CompareMem (D->New, D->Old, SNAP_SIZE) != 0;
  }
  for (UINTN I = 0; I < Used; I++) {
    ELISH_DISK *D = &Disks[I];
    if (!D->Changed) { continue; }
    D->Touched = TRUE;
    S = WriteSnapshot (D, D->New, Verify);
    if (EFI_ERROR (S)) { goto Rollback; }
  }
  if (Switch) {
    S = Card->SetBootLU (Card, NewLu);
    UINT32 ReadLu = 0;
    if (!EFI_ERROR (S)) { S = Card->GetBootLU (Card, &ReadLu); }
    if (!EFI_ERROR (S) && ReadLu != NewLu) { S = EFI_DEVICE_ERROR; }
    if (EFI_ERROR (S)) { goto Rollback; }
  }
  goto Done;
Rollback:
  // Roll back every touched LUN and boot LU. A rollback error must remain visible.
  for (UINTN I = Used; I > 0; I--) {
    ELISH_DISK *D = &Disks[I - 1];
    if (D->Touched && EFI_ERROR (WriteSnapshot (D, D->Old, Verify))) { S = EFI_VOLUME_CORRUPTED; }
  }
  if (Card != NULL) {
    UINT32 ReadLu = 0;
    if (EFI_ERROR (Card->SetBootLU (Card, OldLu)) || EFI_ERROR (Card->GetBootLU (Card, &ReadLu)) || ReadLu != OldLu) { S = EFI_VOLUME_CORRUPTED; }
  }
Done:
  if (Disks != NULL) { for (UINTN I = 0; I < Used; I++) { FreeDisk (&Disks[I]); } FreePool (Disks); }
  if (Verify != NULL) { FreeDiskBuffer (Verify); }
  if (Handles != NULL) { FreePool (Handles); }
  return S;
}

EFI_STATUS ElishRefreshUefiSlot (VOID) { return UpdateSlots (FALSE, ElishSlotNone); }

EFI_STATUS ElishSwitchBootSlot (ELISH_SLOT Target)
{
  EFI_STATUS S = UpdateSlots (TRUE, Target);
  if (EFI_ERROR (S)) { return S; }
  return ElishReboot (FALSE);
}

EFI_STATUS ElishStartMassStorage (VOID)
{
  EFI_GUID App = {0x6e4c1d9a,0x3b2f,0x4e8a,{0x9c,0x71,0x5a,0x0d,0x2b,0x7f,0x1c,0x33}};
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH Node;
  EfiInitializeFwVolDevicepathNode (&Node, &App);
  EFI_HANDLE *Handles = NULL; UINTN Count = 0;
  EFI_STATUS S = gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (S)) { return S; }
  S = EFI_NOT_FOUND;
  for (UINTN I = 0; I < Count; I++) {
    EFI_DEVICE_PATH_PROTOCOL *Path = AppendDevicePathNode (DevicePathFromHandle (Handles[I]), &Node.Header);
    if (Path == NULL) { S = EFI_OUT_OF_RESOURCES; break; }
    EFI_HANDLE Image = NULL;
    S = gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, &Image);
    FreePool (Path);
    if (!EFI_ERROR (S)) { S = gBS->StartImage (Image, NULL, NULL); gBS->UnloadImage (Image); break; }
  }
  FreePool (Handles);
  return S;
}
