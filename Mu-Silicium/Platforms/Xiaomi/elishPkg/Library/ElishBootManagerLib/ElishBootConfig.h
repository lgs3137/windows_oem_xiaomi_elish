// SPDX-License-Identifier: MIT
// ElishBootConfig.h — Portable, zero-heap, zero-EDK2-dependency parsers for
// dynamic Elish Boot Menu OS discovery:
//   1. Optional \elish-boot.cfg key=value config (timeout, default, label overrides, custom entries)
//   2. Boot Loader Specification (\loader\entries\*.conf) title & efi path extraction
//   3. Windows \EFI\Microsoft\Boot\BCD UTF-16LE OS description extraction (e.g. "Windows 11")
//   4. Android Boot Image v4 os_version bitfield decoding (e.g. "Android 14")
//   5. Dynamic \EFI\<Vendor>\ directory name normalization (Title-Case / known brand casing)
#ifndef ELISH_BOOT_CONFIG_H
#define ELISH_BOOT_CONFIG_H

#ifndef ELISH_TYPES_DEFINED
#define ELISH_TYPES_DEFINED
#if defined(ELISH_UEFI_TYPES)
typedef UINT8   elish_u8;
typedef UINT16  elish_u16;
typedef UINT32  elish_u32;
typedef UINT64  elish_u64;
typedef INT16   elish_i16;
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
typedef int16_t  elish_i16;
typedef int32_t  elish_i32;
typedef int64_t  elish_i64;
typedef size_t   elish_usize;
#endif
#endif

#define ELISH_CFG_MAX_CUSTOM   4u
#define ELISH_CFG_LABEL_CAP    48u
#define ELISH_CFG_PATH_CAP     128u

typedef struct {
  char Label[ELISH_CFG_LABEL_CAP];
  char EfiPath[ELISH_CFG_PATH_CAP];
} ELISH_CFG_CUSTOM_ENTRY;

typedef struct {
  elish_u32              TimeoutSec;      /* Default 5; 0 = no auto-boot timeout */
  elish_u32              HasTimeout;
  char                    DefaultMatch[ELISH_CFG_LABEL_CAP];
  char                    WindowsLabel[ELISH_CFG_LABEL_CAP];
  char                    SlotLabel[ELISH_CFG_LABEL_CAP];
  char                    FastbootLabel[ELISH_CFG_LABEL_CAP];
  elish_u32              CustomCount;
  ELISH_CFG_CUSTOM_ENTRY Custom[ELISH_CFG_MAX_CUSTOM];
} ELISH_BOOT_CFG;

static inline char
ElishAsciiLower (char C)
{
  return (C >= 'A' && C <= 'Z') ? (char)(C + ('a' - 'A')) : C;
}

static inline char
ElishAsciiUpper (char C)
{
  return (C >= 'a' && C <= 'z') ? (char)(C - ('a' - 'A')) : C;
}

static inline elish_u32
ElishStrLen (const char *S)
{
  elish_u32 N = 0u;
  if (S != NULL) {
    while (S[N] != '\0') { N++; }
  }
  return N;
}

static inline void
ElishStrCopy (char *Dst, elish_u32 Cap, const char *Src)
{
  if (Dst == NULL || Cap == 0u) { return; }
  elish_u32 i = 0u;
  if (Src != NULL) {
    while (Src[i] != '\0' && i + 1u < Cap) {
      Dst[i] = Src[i];
      i++;
    }
  }
  Dst[i] = '\0';
}

static inline elish_u32
ElishStrCaseEq (const char *A, const char *B)
{
  if (A == NULL || B == NULL) { return 0u; }
  elish_u32 i = 0u;
  while (A[i] != '\0' && B[i] != '\0') {
    if (ElishAsciiLower (A[i]) != ElishAsciiLower (B[i])) { return 0u; }
    i++;
  }
  return (A[i] == '\0' && B[i] == '\0') ? 1u : 0u;
}

static inline elish_u32
ElishStrCaseContains (const char *Haystack, const char *Needle)
{
  if (Haystack == NULL || Needle == NULL || Needle[0] == '\0') { return 0u; }
  elish_u32 HLen = ElishStrLen (Haystack);
  elish_u32 NLen = ElishStrLen (Needle);
  if (NLen > HLen) { return 0u; }
  for (elish_u32 i = 0u; i + NLen <= HLen; i++) {
    elish_u32 Match = 1u;
    for (elish_u32 j = 0u; j < NLen; j++) {
      if (ElishAsciiLower (Haystack[i + j]) != ElishAsciiLower (Needle[j])) {
        Match = 0u;
        break;
      }
    }
    if (Match) { return 1u; }
  }
  return 0u;
}

static inline elish_u32
ElishStrEndsWithCase (const char *Str, const char *Suffix)
{
  elish_u32 SLen = ElishStrLen (Str);
  elish_u32 SufLen = ElishStrLen (Suffix);
  if (SufLen > SLen) { return 0u; }
  return ElishStrCaseEq (Str + (SLen - SufLen), Suffix);
}

static inline void
ElishTrimSlice (const char *Buf, elish_usize Start, elish_usize End, char *Out, elish_u32 Cap)
{
  while (Start < End && (Buf[Start] == ' ' || Buf[Start] == '\t' || Buf[Start] == '\r' || Buf[Start] == '\n')) {
    Start++;
  }
  while (End > Start && (Buf[End - 1u] == ' ' || Buf[End - 1u] == '\t' || Buf[End - 1u] == '\r' || Buf[End - 1u] == '\n')) {
    End--;
  }
  if (End >= Start + 2u && ((Buf[Start] == '"' && Buf[End - 1u] == '"') || (Buf[Start] == '\'' && Buf[End - 1u] == '\''))) {
    Start++;
    End--;
  }
  elish_u32 OutIdx = 0u;
  for (elish_usize i = Start; i < End && OutIdx + 1u < Cap; i++) {
    elish_u8 Ch = (elish_u8)Buf[i];
    if (Ch >= 0x20u && Ch <= 0x7Eu) {
      Out[OutIdx++] = (char)Ch;
    }
  }
  Out[OutIdx] = '\0';
}

/* Normalize an \EFI\<DirName> folder name dynamically into a clean display label. */
static inline void
ElishFormatVendorLabel (const char *DirName, char *Out, elish_u32 Cap)
{
  if (DirName == NULL || DirName[0] == '\0' || Cap == 0u) {
    if (Out != NULL && Cap > 0u) { Out[0] = '\0'; }
    return;
  }
  /* Well-known mixed-case brand normalizations (fallback is generic Title Case) */
  if (ElishStrCaseEq (DirName, "microsoft")) { ElishStrCopy (Out, Cap, "Windows"); return; }
  if (ElishStrCaseEq (DirName, "opensuse"))  { ElishStrCopy (Out, Cap, "openSUSE"); return; }
  if (ElishStrCaseEq (DirName, "nixos"))     { ElishStrCopy (Out, Cap, "NixOS"); return; }
  if (ElishStrCaseEq (DirName, "pop"))       { ElishStrCopy (Out, Cap, "Pop!_OS"); return; }
  if (ElishStrCaseEq (DirName, "centos"))    { ElishStrCopy (Out, Cap, "CentOS"); return; }
  if (ElishStrCaseEq (DirName, "arch"))      { ElishStrCopy (Out, Cap, "Arch Linux"); return; }
  if (ElishStrCaseEq (DirName, "systemd"))   { ElishStrCopy (Out, Cap, "Linux"); return; }
  if (ElishStrCaseEq (DirName, "kali"))      { ElishStrCopy (Out, Cap, "Kali Linux"); return; }

  elish_u32 OutIdx = 0u;
  elish_u32 NewWord = 1u;
  for (elish_u32 i = 0u; DirName[i] != '\0' && OutIdx + 1u < Cap; i++) {
    char C = DirName[i];
    if (C == '_' || C == '-') {
      Out[OutIdx++] = ' ';
      NewWord = 1u;
    } else if ((elish_u8)C >= 0x20u && (elish_u8)C <= 0x7Eu) {
      Out[OutIdx++] = NewWord ? ElishAsciiUpper (C) : C;
      NewWord = (C == ' ') ? 1u : 0u;
    }
  }
  Out[OutIdx] = '\0';
}

/* Format Android Boot Image os_version bitfield (AOSP spec: major=(v>>25)&0x7F, minor=(v>>18)&0x7F).
 * Returns 1 if os_version carried a valid Android major version (1..99), 0 otherwise. */
static inline elish_u32
ElishFormatOtherOsVersionsion (elish_u32 OsVer, char *Out, elish_u32 Cap)
{
  if (OsVer == 0u || Out == NULL || Cap < 12u) {
    return 0u;
  }
  elish_u32 VerBits = (OsVer >> 11) & 0x1FFFFFu;
  elish_u32 Major = (VerBits >> 14) & 0x7Fu;
  elish_u32 Minor = (VerBits >> 7) & 0x7Fu;
  if (Major == 0u || Major > 99u) {
    return 0u;
  }
  const char *Pfx = "Android ";
  elish_u32 p = 0u;
  while (Pfx[p] != '\0' && p + 1u < Cap) { Out[p] = Pfx[p]; p++; }
  if (Major >= 10u && p + 1u < Cap) { Out[p++] = (char)('0' + (Major / 10u)); }
  if (p + 1u < Cap) { Out[p++] = (char)('0' + (Major % 10u)); }
  if (Minor > 0u && Minor <= 9u && p + 3u < Cap) {
    Out[p++] = '.';
    Out[p++] = (char)('0' + Minor);
  }
  Out[p] = '\0';
  return 1u;
}

/* Extract the Windows OS Loader description (e.g. "Windows 11", "Windows 10") from a
 * raw Windows Registry Hive (\EFI\Microsoft\Boot\BCD) buffer.
 * Searches for UTF-16LE "Windows " strings while skipping generic "Windows Boot Manager" /
 * "Windows Boot Loader" / "Windows Memory Tester" / "Windows Recovery" helper entries.
 * Returns 1 if a specific Windows OS description was found, 0 otherwise. */
static inline elish_u32
ElishExtractBcdWindowsLabel (const elish_u8 *Bcd, elish_usize Len, char *Out, elish_u32 Cap)
{
  if (Bcd == NULL || Len < 64u || Out == NULL || Cap < 16u) {
    return 0u;
  }
  /* Verify Windows Registry Hive magic "regf" */
  if (Bcd[0] != 'r' || Bcd[1] != 'e' || Bcd[2] != 'g' || Bcd[3] != 'f') {
    return 0u;
  }
  static const char kPfx[8] = { 'W','i','n','d','o','w','s',' ' };
  char Fallback[ELISH_CFG_LABEL_CAP];
  Fallback[0] = '\0';

  for (elish_usize Off = 4096u; Off + 18u <= Len; Off += 2u) {
    elish_u32 Match = 1u;
    for (elish_u32 k = 0u; k < 8u; k++) {
      if (Bcd[Off + k * 2u] != (elish_u8)kPfx[k] || Bcd[Off + k * 2u + 1u] != 0u) {
        Match = 0u;
        break;
      }
    }
    if (!Match) { continue; }

    /* Decode null-terminated UTF-16LE ASCII string */
    char Cand[ELISH_CFG_LABEL_CAP];
    elish_u32 Clen = 0u;
    elish_usize Pos = Off;
    elish_u32 Valid = 1u;
    while (Pos + 1u < Len && Clen + 1u < ELISH_CFG_LABEL_CAP) {
      elish_u16 Ch = (elish_u16)Bcd[Pos] | ((elish_u16)Bcd[Pos + 1u] << 8);
      Pos += 2u;
      if (Ch == 0u) { break; }
      if (Ch < 0x20u || Ch > 0x7Eu) { Valid = 0u; break; }
      Cand[Clen++] = (char)Ch;
    }
    Cand[Clen] = '\0';
    if (!Valid || Clen < 9u) { continue; }
    /* Skip non-OS BCD descriptions */
    if (ElishStrCaseContains (Cand, "Boot Manager") ||
        ElishStrCaseContains (Cand, "Boot Loader") ||
        ElishStrCaseContains (Cand, "Memory") ||
        ElishStrCaseContains (Cand, "Resume") ||
        ElishStrCaseContains (Cand, "Recovery") ||
        ElishStrCaseContains (Cand, "Debugger") ||
        ElishStrCaseContains (Cand, "EMS") ||
        ElishStrCaseContains (Cand, "Setup")) {
      continue;
    }
    /* Prefer versioned Windows OS labels like "Windows 11" or "Windows 10" immediately */
    if (Cand[8] >= '0' && Cand[8] <= '9') {
      ElishStrCopy (Out, Cap, Cand);
      return 1u;
    }
    if (Fallback[0] == '\0') {
      ElishStrCopy (Fallback, sizeof (Fallback), Cand);
    }
  }
  if (Fallback[0] != '\0') {
    ElishStrCopy (Out, Cap, Fallback);
    return 1u;
  }
  return 0u;
}

/* Parse a Boot Loader Specification (\loader\entries\*.conf) text buffer for `title` and optional `efi`. */
static inline void
ElishParseBlsEntryConf (
  const char *Data,
  elish_usize Len,
  char *OutTitle, elish_u32 TitleCap,
  char *OutEfi,   elish_u32 EfiCap
  )
{
  if (OutTitle != NULL && TitleCap > 0u) { OutTitle[0] = '\0'; }
  if (OutEfi != NULL && EfiCap > 0u)     { OutEfi[0] = '\0'; }
  if (Data == NULL || Len == 0u) { return; }

  elish_usize Pos = 0u;
  while (Pos < Len) {
    elish_usize LineStart = Pos;
    while (Pos < Len && Data[Pos] != '\n') { Pos++; }
    elish_usize LineEnd = Pos;
    if (Pos < Len && Data[Pos] == '\n') { Pos++; }

    while (LineStart < LineEnd && (Data[LineStart] == ' ' || Data[LineStart] == '\t')) { LineStart++; }
    if (LineStart >= LineEnd || Data[LineStart] == '#') { continue; }

    elish_usize KeyEnd = LineStart;
    while (KeyEnd < LineEnd && Data[KeyEnd] != ' ' && Data[KeyEnd] != '\t') { KeyEnd++; }
    elish_usize KeyLen = KeyEnd - LineStart;
    if (KeyLen == 5u &&
        ElishAsciiLower (Data[LineStart + 0u]) == 't' &&
        ElishAsciiLower (Data[LineStart + 1u]) == 'i' &&
        ElishAsciiLower (Data[LineStart + 2u]) == 't' &&
        ElishAsciiLower (Data[LineStart + 3u]) == 'l' &&
        ElishAsciiLower (Data[LineStart + 4u]) == 'e') {
      if (OutTitle != NULL && OutTitle[0] == '\0') {
        ElishTrimSlice (Data, KeyEnd, LineEnd, OutTitle, TitleCap);
      }
    } else if (KeyLen == 3u &&
               ElishAsciiLower (Data[LineStart + 0u]) == 'e' &&
               ElishAsciiLower (Data[LineStart + 1u]) == 'f' &&
               ElishAsciiLower (Data[LineStart + 2u]) == 'i') {
      if (OutEfi != NULL && OutEfi[0] == '\0') {
        ElishTrimSlice (Data, KeyEnd, LineEnd, OutEfi, EfiCap);
        /* Convert forward slashes to UEFI backslashes */
        for (elish_u32 k = 0u; OutEfi[k] != '\0'; k++) {
          if (OutEfi[k] == '/') { OutEfi[k] = '\\'; }
        }
      }
    }
  }
}

/* Parse optional \elish-boot.cfg ASCII text into ELISH_BOOT_CFG. */
static inline void
ElishInitBootCfg (ELISH_BOOT_CFG *Cfg)
{
  if (Cfg == NULL) { return; }
  Cfg->TimeoutSec = 5u;
  Cfg->HasTimeout = 0u;
  Cfg->DefaultMatch[0] = '\0';
  Cfg->WindowsLabel[0] = '\0';
  Cfg->SlotLabel[0] = '\0';
  Cfg->FastbootLabel[0] = '\0';
  Cfg->CustomCount = 0u;
  for (elish_u32 i = 0u; i < ELISH_CFG_MAX_CUSTOM; i++) {
    Cfg->Custom[i].Label[0] = '\0';
    Cfg->Custom[i].EfiPath[0] = '\0';
  }
}

static inline void
ElishParseBootCfg (const char *Data, elish_usize Len, ELISH_BOOT_CFG *Cfg)
{
  if (Data == NULL || Len == 0u || Cfg == NULL) { return; }

  elish_usize Pos = 0u;
  while (Pos < Len) {
    elish_usize LineStart = Pos;
    while (Pos < Len && Data[Pos] != '\n') { Pos++; }
    elish_usize LineEnd = Pos;
    if (Pos < Len && Data[Pos] == '\n') { Pos++; }

    while (LineStart < LineEnd && (Data[LineStart] == ' ' || Data[LineStart] == '\t')) { LineStart++; }
    if (LineStart >= LineEnd || Data[LineStart] == '#' || Data[LineStart] == ';') { continue; }

    elish_usize Eq = LineStart;
    while (Eq < LineEnd && Data[Eq] != '=') { Eq++; }
    if (Eq >= LineEnd) { continue; }

    char Key[32];
    char Val[ELISH_CFG_LABEL_CAP + ELISH_CFG_PATH_CAP + 4u];
    ElishTrimSlice (Data, LineStart, Eq, Key, sizeof (Key));
    ElishTrimSlice (Data, Eq + 1u, LineEnd, Val, sizeof (Val));
    if (Key[0] == '\0' || Val[0] == '\0') { continue; }

    if (ElishStrCaseEq (Key, "timeout")) {
      elish_u32 Sec = 0u;
      elish_u32 Ok = 1u;
      for (elish_u32 i = 0u; Val[i] != '\0'; i++) {
        if (Val[i] < '0' || Val[i] > '9') { Ok = 0u; break; }
        Sec = Sec * 10u + (elish_u32)(Val[i] - '0');
        if (Sec > 60u) { Sec = 60u; break; }
      }
      if (Ok) {
        Cfg->TimeoutSec = Sec;
        Cfg->HasTimeout = 1u;
      }
    } else if (ElishStrCaseEq (Key, "default")) {
      ElishStrCopy (Cfg->DefaultMatch, sizeof (Cfg->DefaultMatch), Val);
    } else if (ElishStrCaseEq (Key, "windows_label")) {
      ElishStrCopy (Cfg->WindowsLabel, sizeof (Cfg->WindowsLabel), Val);
    } else if (ElishStrCaseEq (Key, "slot_label") ||
               ElishStrCaseEq (Key, "android_label") || ElishStrCaseEq (Key, "hyperos_label")) {
      // Migrate the previous example's Android label to the actual action.
      ElishStrCopy (Cfg->SlotLabel, sizeof (Cfg->SlotLabel),
        !ElishStrCaseEq (Key, "slot_label") && ElishStrCaseEq (Val, "Android") ? "Switch Slot" : Val);
    } else if (ElishStrCaseEq (Key, "fastboot_label")) {
      ElishStrCopy (Cfg->FastbootLabel, sizeof (Cfg->FastbootLabel), Val);
    } else if (ElishStrCaseEq (Key, "entry") && Cfg->CustomCount < ELISH_CFG_MAX_CUSTOM) {
      /* Format: entry = Display Label | \EFI\Vendor\loader.efi */
      elish_usize Bar = 0u;
      elish_usize VLen = ElishStrLen (Val);
      while (Bar < VLen && Val[Bar] != '|') { Bar++; }
      if (Bar > 0u && Bar + 1u < VLen) {
        ELISH_CFG_CUSTOM_ENTRY *E = &Cfg->Custom[Cfg->CustomCount];
        ElishTrimSlice (Val, 0u, Bar, E->Label, sizeof (E->Label));
        ElishTrimSlice (Val, Bar + 1u, VLen, E->EfiPath, sizeof (E->EfiPath));
        for (elish_u32 k = 0u; E->EfiPath[k] != '\0'; k++) {
          if (E->EfiPath[k] == '/') { E->EfiPath[k] = '\\'; }
        }
        if (E->Label[0] != '\0' && E->EfiPath[0] != '\0') {
          Cfg->CustomCount++;
        }
      }
    }
  }
}

#endif /* ELISH_BOOT_CONFIG_H */
