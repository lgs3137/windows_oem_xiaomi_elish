// SPDX-License-Identifier: MIT
// ElishSlotCore.h — Portable Qualcomm ABL GPT validation and mutation helpers.
// GPT A/B active-slot helpers for Xiaomi Pad 5 Pro / SM8250.
//
// Zero OS / EDK2 dependencies so both UEFI and ASan/UBSan
// host unit tests execute the EXACT same C logic and IEEE CRC32 math.
#ifndef ELISH_SLOT_CORE_H
#define ELISH_SLOT_CORE_H

#ifndef ELISH_TYPES_DEFINED
#define ELISH_TYPES_DEFINED
#if defined(ELISH_UEFI_TYPES)
typedef UINT8   elish_u8;
typedef UINT16  elish_u16;
typedef UINT32  elish_u32;
typedef UINT64  elish_u64;
typedef INT32   elish_i32;
typedef INT64   elish_i64;
typedef UINTN   elish_usize;
#else
#include <stdint.h>
#include <stddef.h>
typedef uint8_t  elish_u8;
typedef uint16_t elish_u16;
typedef uint32_t elish_u32;
typedef uint64_t elish_u64;
typedef int32_t  elish_i32;
typedef int64_t  elish_i64;
typedef size_t   elish_usize;
#endif
#endif

/* Qualcomm ABL GPT Partition Attributes (bits 48..55):
 *   bits 48..49: priority        (0..3)
 *   bit  50:     active          (0/1)
 *   bits 51..53: tries_remaining (0..7)
 *   bit  54:     successful      (0/1)
 *   bit  55:     unbootable      (0/1)
 */
#define ELISH_GPT_ATTR_AB_MASK      0x00FF000000000000ULL
#define ELISH_GPT_ATTR_ACTIVE_BIT   0x0004000000000000ULL
#define ELISH_GPT_ATTR_TARGET_SLOT  0x007F000000000000ULL /* prio=3 | active=1 | tries=7 | ok=1 */
#define ELISH_GPT_ATTR_OLD_SLOT     0x007A000000000000ULL /* prio=2 | active=0 | tries=7 | ok=1 */

/* Qualcomm inactive A/B slot PartitionTypeGUID (77036cd4-03d5-42bb-8ed1-37e5a88baa34).
 * XBL & ABL locate active firmware/boot partitions (aop/tz/hyp/abl/boot/vbmeta/...) by
 * PartitionTypeGUID, tagging the inactive slot's entries with this GUID. Switching slots
 * MUST swap PartitionTypeGUIDs between paired *_a / *_b entries AND update UFS bBootLunEn! */
static inline elish_u32
ElishGuidEquals (const elish_u8 *A, const elish_u8 *B)
{
  elish_u32 Diff = 0u;
  for (elish_u32 i = 0u; i < 16u; i++) {
    Diff |= (elish_u32)(A[i] ^ B[i]);
  }
  return (Diff == 0u) ? 1u : 0u;
}

static inline elish_u32
ElishGuidIsInactiveSlot (const elish_u8 *Guid16)
{
  static const elish_u8 kInactiveGuid[16] = {
    0xd4u, 0x6cu, 0x03u, 0x77u, /* 77036cd4 LE */
    0xd5u, 0x03u,               /* 03d5 LE */
    0xbbu, 0x42u,               /* 42bb LE */
    0x8eu, 0xd1u,               /* 8ed1 BE */
    0x37u, 0xe5u, 0xa8u, 0x8bu, 0xaau, 0x34u
  };
  return ElishGuidEquals (Guid16, kInactiveGuid);
}

static inline void
ElishSwapTypeGuid16 (elish_u8 *EntryA, elish_u8 *EntryB)
{
  for (elish_u32 i = 0u; i < 16u; i++) {
    elish_u8 Tmp = EntryA[i];
    EntryA[i] = EntryB[i];
    EntryB[i] = Tmp;
  }
}

#define ELISH_GPT_SECTOR_SIZE       4096u
#define ELISH_GPT_ENTRY_SIZE        128u
#define ELISH_GPT_MAX_ENTRIES       256u
#define ELISH_UEFI_MAX_KERNEL_SIZE  (8u * 1024u * 1024u)

typedef enum {
  ElishSlotNone = -1,
  ElishSlotA    = 0,
  ElishSlotB    = 1
} ELISH_SLOT;

typedef enum {
  ElishBootImgUnknown  = 0,
  ElishBootImgUefi     = 1,
  ElishBootImgAndroid  = 2
} ELISH_BOOTIMG_KIND;

typedef struct {
  elish_u32 Valid;
  elish_u64 StartLba;
  elish_u64 EndLba;
  elish_u64 Attributes;
} ELISH_GPT_BOOT_INFO;

static inline elish_u16
ElishReadLe16 (const elish_u8 *P)
{
  return (elish_u16)P[0] | ((elish_u16)P[1] << 8);
}

static inline elish_u32
ElishReadLe32 (const elish_u8 *P)
{
  return (elish_u32)P[0]
       | ((elish_u32)P[1] << 8)
       | ((elish_u32)P[2] << 16)
       | ((elish_u32)P[3] << 24);
}

static inline elish_u64
ElishReadLe64 (const elish_u8 *P)
{
  return (elish_u64)ElishReadLe32 (P)
       | ((elish_u64)ElishReadLe32 (P + 4) << 32);
}

static inline void
ElishWriteLe32 (elish_u8 *P, elish_u32 V)
{
  P[0] = (elish_u8)(V & 0xFFu);
  P[1] = (elish_u8)((V >> 8) & 0xFFu);
  P[2] = (elish_u8)((V >> 16) & 0xFFu);
  P[3] = (elish_u8)((V >> 24) & 0xFFu);
}

static inline void
ElishWriteLe64 (elish_u8 *P, elish_u64 V)
{
  ElishWriteLe32 (P, (elish_u32)(V & 0xFFFFFFFFu));
  ElishWriteLe32 (P + 4, (elish_u32)(V >> 32));
}

/* Standard IEEE 802.3 / UEFI GPT CRC32 (matches gBS->CalculateCrc32 bit-for-bit). */
static inline elish_u32
ElishCrc32 (const elish_u8 *Data, elish_usize Len)
{
  elish_u32 Crc = 0xFFFFFFFFu;
  for (elish_usize i = 0u; i < Len; i++) {
    Crc ^= (elish_u32)Data[i];
    for (elish_u32 b = 0u; b < 8u; b++) {
      elish_u32 Mask = (elish_u32)(-(elish_i32)(Crc & 1u));
      Crc = (Crc >> 1) ^ (0xEDB88320u & Mask);
    }
  }
  return ~Crc;
}

static inline elish_u32
ElishGptEntryIsUsed (const elish_u8 *Entry)
{
  elish_u32 NonZero = 0u;
  for (elish_u32 i = 0u; i < 16u; i++) {
    NonZero |= Entry[i];
  }
  return (NonZero != 0u) ? 1u : 0u;
}

/* Return ElishSlotA if UTF-16LE partition name ends with "_a",
 * ElishSlotB if it ends with "_b", or ElishSlotNone otherwise. */
static inline ELISH_SLOT
ElishGptEntrySlot (const elish_u8 *Entry)
{
  if (!ElishGptEntryIsUsed (Entry)) {
    return ElishSlotNone;
  }
  elish_u32 Len = 0u;
  while (Len < 36u) {
    elish_u16 Ch = ElishReadLe16 (Entry + 56u + Len * 2u);
    if (Ch == 0u) {
      break;
    }
    Len++;
  }
  if (Len < 3u) {
    return ElishSlotNone;
  }
  elish_u16 Penult = ElishReadLe16 (Entry + 56u + (Len - 2u) * 2u);
  elish_u16 Last   = ElishReadLe16 (Entry + 56u + (Len - 1u) * 2u);
  if (Penult == (elish_u16)'_') {
    if (Last == (elish_u16)'a') {
      return ElishSlotA;
    }
    if (Last == (elish_u16)'b') {
      return ElishSlotB;
    }
  }
  return ElishSlotNone;
}

static inline elish_u32
ElishGptEntryNameEqualsAscii (const elish_u8 *Entry, const char *Ascii)
{
  if (!ElishGptEntryIsUsed (Entry)) {
    return 0u;
  }
  elish_u32 i = 0u;
  while (i < 36u && Ascii[i] != '\0') {
    elish_u16 Ch = ElishReadLe16 (Entry + 56u + i * 2u);
    if (Ch != (elish_u16)(elish_u8)Ascii[i]) {
      return 0u;
    }
    i++;
  }
  if (Ascii[i] != '\0') {
    return 0u;
  }
  if (i < 36u && ElishReadLe16 (Entry + 56u + i * 2u) != 0u) {
    return 0u;
  }
  return 1u;
}

/* Validate a Primary GPT Header at LBA 1 and its Partition Entry Array CRC32. */
static inline elish_u32
ElishValidateGptPrimary (
  const elish_u8 *PrimHdr,
  const elish_u8 *Entries,
  elish_u32      *OutHsz,
  elish_u32      *OutNpe,
  elish_u64      *OutAltLba,
  elish_u64      *OutPelba
  )
{
  static const elish_u8 Sig[8] = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' };
  for (elish_u32 i = 0u; i < 8u; i++) {
    if (PrimHdr[i] != Sig[i]) {
      return 0u;
    }
  }
  elish_u32 Hsz   = ElishReadLe32 (PrimHdr + 12u);
  elish_u32 Hcrc  = ElishReadLe32 (PrimHdr + 16u);
  elish_u64 MyLba = ElishReadLe64 (PrimHdr + 24u);
  elish_u64 AltLba = ElishReadLe64 (PrimHdr + 32u);
  elish_u64 Pelba = ElishReadLe64 (PrimHdr + 72u);
  elish_u32 Npe   = ElishReadLe32 (PrimHdr + 80u);
  elish_u32 Pesz  = ElishReadLe32 (PrimHdr + 84u);
  elish_u32 Pecrc = ElishReadLe32 (PrimHdr + 88u);

  if (Hsz < 92u || Hsz > 512u || Pesz != ELISH_GPT_ENTRY_SIZE ||
      Npe == 0u || Npe > ELISH_GPT_MAX_ENTRIES || MyLba != 1ULL || AltLba <= 1ULL) {
    return 0u;
  }

  /* Verify Primary Header CRC32 */
  elish_u8 TmpHdr[512];
  for (elish_u32 i = 0u; i < Hsz; i++) {
    TmpHdr[i] = PrimHdr[i];
  }
  ElishWriteLe32 (TmpHdr + 16u, 0u);
  if (ElishCrc32 (TmpHdr, Hsz) != Hcrc) {
    return 0u;
  }

  /* Verify Partition Entry Array CRC32 (if Entries buffer provided) */
  if (Entries != NULL) {
    if (ElishCrc32 (Entries, (elish_usize)Npe * ELISH_GPT_ENTRY_SIZE) != Pecrc) {
      return 0u;
    }
  }

  if (OutHsz)    { *OutHsz    = Hsz; }
  if (OutNpe)    { *OutNpe    = Npe; }
  if (OutAltLba) { *OutAltLba = AltLba; }
  if (OutPelba)  { *OutPelba  = Pelba; }
  return 1u;
}

/* Validate a Backup GPT Header at AltLba matching the Primary GPT parameters. */
static inline elish_u32
ElishValidateGptBackup (
  const elish_u8 *BakHdr,
  elish_u64       ExpectedAltLba,
  elish_u64       PrimPelba,
  elish_u64       EntryBlocks,
  elish_u32       ExpectedNpe,
  elish_u64      *OutBakPelba
  )
{
  static const elish_u8 Sig[8] = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' };
  if (BakHdr == NULL) {
    return 0u;
  }
  for (elish_u32 i = 0u; i < 8u; i++) {
    if (BakHdr[i] != Sig[i]) {
      return 0u;
    }
  }
  elish_u32 Hsz      = ElishReadLe32 (BakHdr + 12u);
  elish_u32 Hcrc     = ElishReadLe32 (BakHdr + 16u);
  elish_u64 MyLba    = ElishReadLe64 (BakHdr + 24u);
  elish_u64 AltLba   = ElishReadLe64 (BakHdr + 32u);
  elish_u64 BakPelba = ElishReadLe64 (BakHdr + 72u);
  elish_u32 Npe      = ElishReadLe32 (BakHdr + 80u);
  elish_u32 Pesz     = ElishReadLe32 (BakHdr + 84u);

  if (Hsz < 92u || Hsz > 512u || Pesz != ELISH_GPT_ENTRY_SIZE ||
      Npe != ExpectedNpe || MyLba != ExpectedAltLba || AltLba != 1ULL) {
    return 0u;
  }
  if (BakPelba < PrimPelba + EntryBlocks || BakPelba + EntryBlocks > ExpectedAltLba) {
    return 0u;
  }

  elish_u8 TmpHdr[512];
  for (elish_u32 i = 0u; i < Hsz; i++) {
    TmpHdr[i] = BakHdr[i];
  }
  ElishWriteLe32 (TmpHdr + 16u, 0u);
  if (ElishCrc32 (TmpHdr, Hsz) != Hcrc) {
    return 0u;
  }

  if (OutBakPelba) {
    *OutBakPelba = BakPelba;
  }
  return 1u;
}

/* Inspect GPT entry array for boot_a and boot_b. Returns 1 if BOTH are present. */
static inline elish_u32
ElishFindBootAbEntries (
  const elish_u8      *Entries,
  elish_u32            Npe,
  ELISH_GPT_BOOT_INFO *OutBootA,
  ELISH_GPT_BOOT_INFO *OutBootB
  )
{
  OutBootA->Valid = 0u;
  OutBootB->Valid = 0u;
  for (elish_u32 i = 0u; i < Npe; i++) {
    const elish_u8 *E = Entries + (elish_usize)i * ELISH_GPT_ENTRY_SIZE;
    if (ElishGptEntryNameEqualsAscii (E, "boot_a")) {
      OutBootA->Valid      = 1u;
      OutBootA->StartLba   = ElishReadLe64 (E + 32u);
      OutBootA->EndLba     = ElishReadLe64 (E + 40u);
      OutBootA->Attributes = ElishReadLe64 (E + 48u);
    } else if (ElishGptEntryNameEqualsAscii (E, "boot_b")) {
      OutBootB->Valid      = 1u;
      OutBootB->StartLba   = ElishReadLe64 (E + 32u);
      OutBootB->EndLba     = ElishReadLe64 (E + 40u);
      OutBootB->Attributes = ElishReadLe64 (E + 48u);
    }
  }
  return (OutBootA->Valid && OutBootB->Valid) ? 1u : 0u;
}

/* Determine active A/B slot from boot_a and boot_b GPT attributes. */
static inline ELISH_SLOT
ElishDetectActiveSlot (elish_u64 AttrA, elish_u64 AttrB)
{
  elish_u32 ActA = ((AttrA & ELISH_GPT_ATTR_ACTIVE_BIT) != 0ULL) ? 1u : 0u;
  elish_u32 ActB = ((AttrB & ELISH_GPT_ATTR_ACTIVE_BIT) != 0ULL) ? 1u : 0u;
  if (ActA && !ActB) {
    return ElishSlotA;
  }
  if (ActB && !ActA) {
    return ElishSlotB;
  }
  elish_u32 PrioA = (elish_u32)((AttrA >> 48) & 3ULL);
  elish_u32 PrioB = (elish_u32)((AttrB >> 48) & 3ULL);
  return (PrioB > PrioA) ? ElishSlotB : ElishSlotA;
}

static inline elish_u32
ElishGptEntriesAreAbPair (const elish_u8 *EntryA, const elish_u8 *EntryB)
{
  if (ElishGptEntrySlot (EntryA) != ElishSlotA ||
      ElishGptEntrySlot (EntryB) != ElishSlotB) {
    return 0u;
  }
  elish_u32 LenA = 0u, LenB = 0u;
  while (LenA < 36u && ElishReadLe16 (EntryA + 56u + LenA * 2u) != 0u) {
    LenA++;
  }
  while (LenB < 36u && ElishReadLe16 (EntryB + 56u + LenB * 2u) != 0u) {
    LenB++;
  }
  if (LenA != LenB || LenA < 3u) {
    return 0u;
  }
  for (elish_u32 i = 0u; i + 2u < LenA; i++) {
    if (ElishReadLe16 (EntryA + 56u + i * 2u) != ElishReadLe16 (EntryB + 56u + i * 2u)) {
      return 0u;
    }
  }
  return 1u;
}

/* Apply 1:1 Qualcomm ABL / bootctrl A/B active slot switch in-place on a LUN's
 * Primary GPT Header, Partition Entry Array, and optional Backup GPT Header:
 *   1. For every paired <name>_a / <name>_b on the same LUN (LUN4 & LUN0),
 *      swap PartitionTypeGUID (bytes 0..15) onto TargetSlot if TargetSlot
 *      currently holds Qualcomm's inactive GUID (77036cd4-03d5-42bb-8ed1-37e5a88baa34)
 *      or if the non-target slot currently holds the ACTIVE_BIT (idempotent!).
 *   2. Update A/B GPT attributes (bits 55:48): TargetSlot -> 0x7F (prio=3,
 *      active=1, tries=7, ok=1); OldSlot -> 0x7A (prio=2, active=0, tries=7, ok=1),
 *      preserving bits 63:56 and bits 47:0.
 *   3. Recompute PartitionEntryArrayCRC32 and HeaderCRC32 on BOTH Primary & Backup.
 *
 * Returns the number of *_a / *_b GPT entries updated (0 = LUN had no A/B entries
 * and MUST NOT be written back).
 */
static inline elish_u32
ElishSwitchGptLunSlotInPlace (
  elish_u8  *PrimHdr,
  elish_u8  *Entries,
  elish_u32  Npe,
  elish_u8  *BakHdr,      /* Optional: may be NULL if backup header unavailable */
  ELISH_SLOT TargetSlot
  )
{
  if (PrimHdr == NULL || Entries == NULL || Npe == 0u || Npe > ELISH_GPT_MAX_ENTRIES) {
    return 0u;
  }
  if (TargetSlot != ElishSlotA && TargetSlot != ElishSlotB) {
    return 0u;
  }

  elish_u32 PrimHsz = ElishReadLe32 (PrimHdr + 12u);
  if (PrimHsz < 92u || PrimHsz > 512u) {
    return 0u;
  }

  /* Pass 1: Swap PartitionTypeGUIDs between paired <base>_a and <base>_b on this LUN
   * (1:1 Qualcomm bootctrl/gpt-utils parity — MUST happen BEFORE overwriting ACTIVE_BIT!). */
  for (elish_u32 i = 0u; i < Npe; i++) {
    elish_u8 *EA = Entries + (elish_usize)i * ELISH_GPT_ENTRY_SIZE;
    if (ElishGptEntrySlot (EA) != ElishSlotA) {
      continue;
    }
    for (elish_u32 j = 0u; j < Npe; j++) {
      elish_u8 *EB = Entries + (elish_usize)j * ELISH_GPT_ENTRY_SIZE;
      if (!ElishGptEntriesAreAbPair (EA, EB)) {
        continue;
      }
      elish_u8 *ETarget = (TargetSlot == ElishSlotA) ? EA : EB;
      elish_u8 *EOld    = (TargetSlot == ElishSlotA) ? EB : EA;
      if (!ElishGuidEquals (ETarget, EOld)) {
        elish_u32 TgtInact = ElishGuidIsInactiveSlot (ETarget);
        elish_u32 OldInact = ElishGuidIsInactiveSlot (EOld);
        elish_u32 OldAct   = ((ElishReadLe64 (EOld + 48u) & ELISH_GPT_ATTR_ACTIVE_BIT) != 0ULL) ? 1u : 0u;
        elish_u32 TgtAct   = ((ElishReadLe64 (ETarget + 48u) & ELISH_GPT_ATTR_ACTIVE_BIT) != 0ULL) ? 1u : 0u;
        if ((TgtInact && !OldInact) || (!TgtInact && !OldInact && OldAct && !TgtAct)) {
          ElishSwapTypeGuid16 (ETarget, EOld);
        }
      }
      break;
    }
  }

  /* Pass 2: Update A/B GPT attributes (bits 55:48) across all *_a / *_b entries on this LUN */
  elish_u32 Modified = 0u;
  for (elish_u32 i = 0u; i < Npe; i++) {
    elish_u8 *E = Entries + (elish_usize)i * ELISH_GPT_ENTRY_SIZE;
    ELISH_SLOT Slot = ElishGptEntrySlot (E);
    if (Slot == ElishSlotNone) {
      continue;
    }
    elish_u64 Attr = ElishReadLe64 (E + 48u);
    Attr &= ~ELISH_GPT_ATTR_AB_MASK;
    if (Slot == TargetSlot) {
      Attr |= ELISH_GPT_ATTR_TARGET_SLOT;
    } else {
      Attr |= ELISH_GPT_ATTR_OLD_SLOT;
    }
    ElishWriteLe64 (E + 48u, Attr);
    Modified++;
  }

  if (Modified == 0u) {
    return 0u;
  }

  elish_u32 NewPecrc = ElishCrc32 (Entries, (elish_usize)Npe * ELISH_GPT_ENTRY_SIZE);

  /* Update Primary GPT Header */
  ElishWriteLe32 (PrimHdr + 88u, NewPecrc);
  ElishWriteLe32 (PrimHdr + 16u, 0u);
  elish_u32 NewPrimHcrc = ElishCrc32 (PrimHdr, PrimHsz);
  ElishWriteLe32 (PrimHdr + 16u, NewPrimHcrc);

  /* Update Backup GPT Header if provided and structurally valid */
  if (BakHdr != NULL) {
    static const elish_u8 Sig[8] = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' };
    elish_u32 SigOk = 1u;
    for (elish_u32 i = 0u; i < 8u; i++) {
      if (BakHdr[i] != Sig[i]) {
        SigOk = 0u;
        break;
      }
    }
    elish_u32 BakHsz  = ElishReadLe32 (BakHdr + 12u);
    elish_u32 BakNpe  = ElishReadLe32 (BakHdr + 80u);
    elish_u32 BakPesz = ElishReadLe32 (BakHdr + 84u);
    if (SigOk && BakHsz >= 92u && BakHsz <= 512u && BakNpe == Npe && BakPesz == ELISH_GPT_ENTRY_SIZE) {
      ElishWriteLe32 (BakHdr + 88u, NewPecrc);
      ElishWriteLe32 (BakHdr + 16u, 0u);
      elish_u32 NewBakHcrc = ElishCrc32 (BakHdr, BakHsz);
      ElishWriteLe32 (BakHdr + 16u, NewBakHcrc);
    }
  }

  return Modified;
}

/* Refresh ONLY TargetSlot's (*_a or *_b) partition attributes to ELISH_GPT_ATTR_TARGET_SLOT
 * (prio=3 | active=1 | tries=7 | successful=1 | unbootable=0) on a single LUN,
 * leaving ALL other-slot and non-slotted entries completely untouched (zero GUID swaps).
 * Returns number of modified entries (0 = already clean -> skip disk write). */
static inline elish_u32
ElishRefreshSlotGptLunInPlace (
  elish_u8  *PrimHdr,
  elish_u8  *Entries,
  elish_u32  Npe,
  elish_u8  *BakHdr,
  ELISH_SLOT TargetSlot
  )
{
  if (PrimHdr == NULL || Entries == NULL || Npe == 0u || Npe > ELISH_GPT_MAX_ENTRIES) {
    return 0u;
  }
  if (TargetSlot != ElishSlotA && TargetSlot != ElishSlotB) {
    return 0u;
  }
  elish_u32 PrimHsz = ElishReadLe32 (PrimHdr + 12u);
  if (PrimHsz < 92u || PrimHsz > 512u) {
    return 0u;
  }

  elish_u32 Modified = 0u;
  for (elish_u32 i = 0u; i < Npe; i++) {
    elish_u8 *E = Entries + (elish_usize)i * ELISH_GPT_ENTRY_SIZE;
    if (ElishGptEntrySlot (E) != TargetSlot) {
      continue;
    }
    elish_u64 Attr = ElishReadLe64 (E + 48u);
    if ((Attr & ELISH_GPT_ATTR_AB_MASK) == ELISH_GPT_ATTR_TARGET_SLOT) {
      continue;
    }
    Attr = (Attr & ~ELISH_GPT_ATTR_AB_MASK) | ELISH_GPT_ATTR_TARGET_SLOT;
    ElishWriteLe64 (E + 48u, Attr);
    Modified++;
  }

  if (Modified == 0u) {
    return 0u;
  }

  elish_u32 NewPecrc = ElishCrc32 (Entries, (elish_usize)Npe * ELISH_GPT_ENTRY_SIZE);
  ElishWriteLe32 (PrimHdr + 88u, NewPecrc);
  ElishWriteLe32 (PrimHdr + 16u, 0u);
  ElishWriteLe32 (PrimHdr + 16u, ElishCrc32 (PrimHdr, PrimHsz));

  if (BakHdr != NULL) {
    static const elish_u8 Sig[8] = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' };
    elish_u32 SigOk = 1u;
    for (elish_u32 i = 0u; i < 8u; i++) {
      if (BakHdr[i] != Sig[i]) {
        SigOk = 0u;
        break;
      }
    }
    elish_u32 BakHsz  = ElishReadLe32 (BakHdr + 12u);
    elish_u32 BakNpe  = ElishReadLe32 (BakHdr + 80u);
    elish_u32 BakPesz = ElishReadLe32 (BakHdr + 84u);
    if (SigOk && BakHsz >= 92u && BakHsz <= 512u && BakNpe == Npe && BakPesz == ELISH_GPT_ENTRY_SIZE) {
      ElishWriteLe32 (BakHdr + 88u, NewPecrc);
      ElishWriteLe32 (BakHdr + 16u, 0u);
      ElishWriteLe32 (BakHdr + 16u, ElishCrc32 (BakHdr, BakHsz));
    }
  }

  return Modified;
}

static inline elish_u32
ElishRefreshSlotAGptLunInPlace (
  elish_u8  *PrimHdr,
  elish_u8  *Entries,
  elish_u32  Npe,
  elish_u8  *BakHdr
  )
{
  return ElishRefreshSlotGptLunInPlace (PrimHdr, Entries, Npe, BakHdr, ElishSlotA);
}

#endif /* ELISH_SLOT_CORE_H */
