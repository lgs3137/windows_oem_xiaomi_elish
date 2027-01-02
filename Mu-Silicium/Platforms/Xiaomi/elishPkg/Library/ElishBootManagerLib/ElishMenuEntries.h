// SPDX-License-Identifier: MIT
#ifndef ELISH_MENU_ENTRIES_H
#define ELISH_MENU_ENTRIES_H
#include "ElishBootConfig.h"
#include "ElishMenuLabels.h"

typedef enum {
  ElishActionEfi = 0,
  ElishActionSwitchSlot = 1,
  ElishActionFastboot = 2,
  ElishActionMassStorage = 3,
  ElishActionFirmware = 4,
  ElishActionShutdown = 5
} ELISH_ENTRY_ACTION;

// Display order is independent from filesystem enumeration order and custom labels.
static inline elish_u32
ElishEntryRank (ELISH_ENTRY_ACTION Action, const char *Path)
{
  if (Action == ElishActionSwitchSlot) { return 2u; }
  if (Action == ElishActionFastboot) { return 4u; }
  if (Action == ElishActionMassStorage) { return 5u; }
  if (Action == ElishActionFirmware) { return 6u; }
  if (Action == ElishActionShutdown) { return 7u; }
  if (ElishStrCaseContains (Path, "bootmgfw.efi")) { return 0u; }
  if (ElishStrCaseContains (Path, "grub") || ElishStrCaseContains (Path, "shim") ||
      ElishStrCaseContains (Path, "systemd-boot") || ElishStrCaseContains (Path, "linux") ||
      ElishStrCaseContains (Path, "refind")) { return 1u; }
  return 3u;
}
static inline const char *
ElishFixedEntryLabel (ELISH_ENTRY_ACTION Action, const char *Path)
{
  if (Action == ElishActionSwitchSlot) { return ELISH_LABEL_SLOT; }
  if (Action == ElishActionFastboot) { return ELISH_LABEL_FASTBOOT; }
  if (Action == ElishActionMassStorage) { return ELISH_LABEL_STORAGE; }
  if (Action == ElishActionFirmware) { return ELISH_LABEL_FIRMWARE; }
  if (Action == ElishActionShutdown) { return ELISH_LABEL_SHUTDOWN; }
  if (ElishEntryRank (Action, Path) == 0) { return "Windows 11"; }
  if (ElishEntryRank (Action, Path) == 1) { return "Linux"; }
  return NULL;
}
#endif
