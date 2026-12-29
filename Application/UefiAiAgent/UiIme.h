/** @file
  Native Pre-OS UEFI Chinese Pinyin IME engine (dictionary loader, syllable
  segmentation, whole-sentence composition, initial-letter shorthand, MRU
  learning, pagination, and UTF-8 commit).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"

#define UI_IME_MAGIC           0x59504155U  // "UAPY"
#define UI_IME_MAX_PREEDIT     48
#define UI_IME_MAX_CANDS       80
#define UI_IME_CAND_BYTES      48
#define UI_IME_PAGE_SIZE       7
#define UI_IME_MRU_MAX         128
#define UI_IME_MRU_KEY_BYTES   24
#define UI_IME_PAGE_STACK_MAX  16

#define UI_IME_FLAG_PHRASE     1U
#define UI_IME_FLAG_SYLLABLE   2U
#define UI_IME_FLAG_SHORTHAND  4U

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
  CHAR8  Key[UI_IME_MRU_KEY_BYTES];
  CHAR8  Word[UI_IME_CAND_BYTES];
} UI_IME_MRU_ITEM;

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
  CHAR8                SegDisplay[UI_IME_MAX_PREEDIT * 2 + 1];
  CHAR8                Cands[UI_IME_MAX_CANDS][UI_IME_CAND_BYTES];
  UINT8                CandConsumeLen[UI_IME_MAX_CANDS];
  UINTN                CandCount;
  UINTN                PageStart;
  UINTN                SelectedInPage;
  UINTN                VisibleOnPage;
  UINTN                PageStack[UI_IME_PAGE_STACK_MAX];
  UINTN                PageStackDepth;
  UI_IME_MRU_ITEM      Mru[UI_IME_MRU_MAX];
  UINTN                MruCount;
  BOOLEAN              MruDirty;
  CHAR8                CompKey[UI_IME_MAX_PREEDIT + 1];
  CHAR8                CompText[UI_IME_CAND_BYTES];
  UINTN                CompSteps;
  BOOLEAN              QuoteOpen;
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
UiImeMoveSelection (
  IN OUT UI_IME_STATE  *Ime,
  IN     INT32         Delta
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
UiImeMapChinesePunctEx (
  IN OUT UI_IME_STATE  *Ime,
  IN     CHAR8         Ch
  );

CONST CHAR8 *
UiImeMapChinesePunct (
  IN CHAR8  Ch
  );

VOID
UiImeLoadMru (
  IN OUT UI_IME_STATE  *Ime,
  IN     CONST CHAR16  *MruPath
  );

VOID
UiImeSaveMru (
  IN OUT UI_IME_STATE  *Ime,
  IN     CONST CHAR16  *MruPath
  );

BOOLEAN
UiImeShouldUseAsciiPunct (
  IN CONST CHAR8  *InputBuf,
  IN UINTN        CursorPos,
  IN CHAR8        Ch
  );
