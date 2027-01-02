// SPDX-License-Identifier: MIT
#ifndef ELISH_MENU_LABELS_H
#define ELISH_MENU_LABELS_H
// Fixed UTF-8 labels, independent of compiler source/execution character sets.
#define ELISH_LABEL_SLOT "\xe5\x88\x87\xe6\x8d\xa2\xe5\x8d\xa1\xe6\xa7\xbd"
#define ELISH_LABEL_FASTBOOT "\xe9\x87\x8d\xe5\x90\xaf\xe5\x88\xb0" "Fastboot"
#define ELISH_LABEL_STORAGE "USB" "\xe5\xa4\xa7\xe5\xae\xb9\xe9\x87\x8f\xe5\xad\x98\xe5\x82\xa8\xe6\xa8\xa1\xe5\xbc\x8f"
#define ELISH_LABEL_FIRMWARE "UEFI" "\xe8\x8f\x9c\xe5\x8d\x95"
#define ELISH_LABEL_SHUTDOWN "\xe5\x85\xb3\xe6\x9c\xba"
static inline unsigned ElishLabelEquals (const char *A, const char *B)
{
  while (*A && *A == *B) { A++; B++; }
  return *A == *B;
}
#endif
