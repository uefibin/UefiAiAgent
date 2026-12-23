/** @file
  Native Pre-OS UEFI Chinese Pinyin IME engine (dictionary loader, lookup,
  prefix completion, syllable segmentation, and UTF-8 commit).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"

#define UI_IME_MAGIC         0x59504155U  // "UAPY"
#define UI_IME_MAX_PREEDIT   32
#define UI_IME_MAX_CANDS     64
#define UI_IME_CAND_BYTES    32
#define UI_IME_PAGE_SIZE     9

#pragma pack(1)
typedef struct {
  UINT32  Magic;
  UINT32  Version;
  UINT32  EntryCount;
  UINT32  StringPoolBytes;
} UI_IME_HEADER;

typedef struct {
  UINT32  KeyOffset;
  UINT32  ValOffset;
  UINT16  KeyLen;
  UINT16  Flags;
} UI_IME_ENTRY;
#pragma pack()

typedef struct {
  BOOLEAN              Loaded;
  BOOLEAN              Enabled;
  UINT8                *DictBuf;
  UINTN                DictSize;
  CONST UI_IME_ENTRY   *Entries;
  UINT32               EntryCount;
  CONST CHAR8          *Pool;
  UINT32               PoolSize;
  CHAR8                Preedit[UI_IME_MAX_PREEDIT + 1];
  UINTN                PreeditLen;
  CHAR8                Cands[UI_IME_MAX_CANDS][UI_IME_CAND_BYTES];
  UINT8                CandConsumeLen[UI_IME_MAX_CANDS];
  UINTN                CandCount;
  UINTN                PageStart;
} UI_IME_STATE;

EFI_STATUS
UiImeInit (
  IN  CONST CHAR16  *DictPath,
  OUT UI_IME_STATE  *Ime
  );

VOID
UiImeFree (
  IN OUT UI_IME_STATE  *Ime
  );

VOID
UiImeToggle (
  IN OUT UI_IME_STATE  *Ime
  );

VOID
UiImeResetPreedit (
  IN OUT UI_IME_STATE  *Ime
  );

VOID
UiImeRebuildCandidates (
  IN OUT UI_IME_STATE  *Ime
  );

BOOLEAN
UiImePushChar (
  IN OUT UI_IME_STATE  *Ime,
  IN     CHAR8         Ch
  );

BOOLEAN
UiImeBackspace (
  IN OUT UI_IME_STATE  *Ime
  );

BOOLEAN
UiImeCommitCandidate (
  IN OUT UI_IME_STATE  *Ime,
  IN     UINTN         CandIdx,
  IN OUT CHAR8         *InputBuf,
  IN OUT UINTN         *InputLen,
  IN OUT UINTN         *CursorPos,
  IN     UINTN         InputBufSize
  );

BOOLEAN
UiImeCommitRawPreedit (
  IN OUT UI_IME_STATE  *Ime,
  IN OUT CHAR8         *InputBuf,
  IN OUT UINTN         *InputLen,
  IN OUT UINTN         *CursorPos,
  IN     UINTN         InputBufSize
  );

VOID
UiImePagePrev (
  IN OUT UI_IME_STATE  *Ime
  );

VOID
UiImePageNext (
  IN OUT UI_IME_STATE  *Ime
  );

CONST CHAR8 *
UiImeMapChinesePunct (
  IN CHAR8  Ch
  );
