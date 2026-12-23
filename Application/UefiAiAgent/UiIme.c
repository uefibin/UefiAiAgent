/** @file
  Native Pre-OS UEFI Chinese Pinyin IME engine.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "UiIme.h"

STATIC
INTN
CompareKeyRange (
  IN CONST CHAR8  *EntryKey,
  IN UINT16       EntryKeyLen,
  IN CONST CHAR8  *Target,
  IN UINTN        TargetLen
  )
{
  UINTN  MinLen = (EntryKeyLen < TargetLen) ? (UINTN)EntryKeyLen : TargetLen;
  UINTN  Idx;

  for (Idx = 0; Idx < MinLen; Idx++) {
    if ((UINT8)EntryKey[Idx] != (UINT8)Target[Idx]) {
      return ((UINT8)EntryKey[Idx] < (UINT8)Target[Idx]) ? -1 : 1;
    }
  }

  if (EntryKeyLen == TargetLen) {
    return 0;
  }

  return (EntryKeyLen < TargetLen) ? -1 : 1;
}

STATIC
INTN
FindLowerBound (
  IN CONST UI_IME_STATE  *Ime,
  IN CONST CHAR8         *Target,
  IN UINTN               TargetLen
  )
{
  INTN  Lo = 0;
  INTN  Hi = (INTN)Ime->EntryCount;

  while (Lo < Hi) {
    INTN                Mid = Lo + (Hi - Lo) / 2;
    CONST UI_IME_ENTRY  *E  = &Ime->Entries[Mid];
    CONST CHAR8         *K;
    INTN                Cmp;

    if ((E->KeyOffset >= Ime->PoolSize) || ((UINTN)E->KeyOffset + E->KeyLen >= Ime->PoolSize)) {
      Lo = Mid + 1;
      continue;
    }

    K   = Ime->Pool + E->KeyOffset;
    Cmp = CompareKeyRange (K, E->KeyLen, Target, TargetLen);
    if (Cmp < 0) {
      Lo = Mid + 1;
    } else {
      Hi = Mid;
    }
  }

  return Lo;
}

STATIC
BOOLEAN
CandidateAlreadyPresent (
  IN CONST UI_IME_STATE  *Ime,
  IN CONST CHAR8         *Text,
  IN UINTN               Len
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < Ime->CandCount; Idx++) {
    if ((AsciiStrLen (Ime->Cands[Idx]) == Len) && (CompareMem (Ime->Cands[Idx], Text, Len) == 0)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
AddCandidateToken (
  IN OUT UI_IME_STATE  *Ime,
  IN     CONST CHAR8   *Token,
  IN     UINTN         Len,
  IN     UINTN         ConsumeLen
  )
{
  if ((Ime->CandCount >= UI_IME_MAX_CANDS) || (Len == 0) || (Len >= UI_IME_CAND_BYTES)) {
    return;
  }

  if (CandidateAlreadyPresent (Ime, Token, Len)) {
    return;
  }

  CopyMem (Ime->Cands[Ime->CandCount], Token, Len);
  Ime->Cands[Ime->CandCount][Len]        = '\0';
  Ime->CandConsumeLen[Ime->CandCount]    = (UINT8)ConsumeLen;
  Ime->CandCount++;
}

STATIC
VOID
AddCandidatesFromEntry (
  IN OUT UI_IME_STATE        *Ime,
  IN     CONST UI_IME_ENTRY  *Entry,
  IN     UINTN               ConsumeLen,
  IN     UINTN               MaxTokensToAdd
  )
{
  CONST CHAR8  *Cur;
  CONST CHAR8  *PoolEnd;
  UINTN        Added = 0;

  if ((Entry == NULL) || (Entry->ValOffset >= Ime->PoolSize)) {
    return;
  }

  Cur     = Ime->Pool + Entry->ValOffset;
  PoolEnd = Ime->Pool + Ime->PoolSize;

  while ((Cur < PoolEnd) && (*Cur != '\0') && (Ime->CandCount < UI_IME_MAX_CANDS) && (Added < MaxTokensToAdd)) {
    CONST CHAR8  *Start;
    UINTN        Len;

    while ((Cur < PoolEnd) && (*Cur == ' ')) {
      Cur++;
    }

    if ((Cur >= PoolEnd) || (*Cur == '\0')) {
      break;
    }

    Start = Cur;
    while ((Cur < PoolEnd) && (*Cur != ' ') && (*Cur != '\0')) {
      Cur++;
    }

    Len = (UINTN)(Cur - Start);
    if (Len > 0) {
      AddCandidateToken (Ime, Start, Len, ConsumeLen);
      Added++;
    }
  }
}

EFI_STATUS
UiImeInit (
  IN  CONST CHAR16  *DictPath,
  OUT UI_IME_STATE  *Ime
  )
{
  EFI_STATUS           Status;
  UINT8                *Data    = NULL;
  UINTN                DataSize = 0;
  CONST UI_IME_HEADER  *Hdr;
  UINTN                TableBytes;
  UINTN                NeedBytes;

  if ((DictPath == NULL) || (Ime == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Ime, sizeof (*Ime));

  Status = AgentReadFileFromEsp (DictPath, 1024U * 1024U, (VOID **)&Data, &DataSize);
  if (EFI_ERROR (Status) || (Data == NULL) || (DataSize < sizeof (UI_IME_HEADER))) {
    if (Data != NULL) {
      FreePool (Data);
    }

    return EFI_ERROR (Status) ? Status : EFI_LOAD_ERROR;
  }

  Hdr = (CONST UI_IME_HEADER *)Data;
  if ((Hdr->Magic != UI_IME_MAGIC) || (Hdr->Version != 1) || (Hdr->EntryCount == 0) || (Hdr->StringPoolBytes == 0)) {
    FreePool (Data);
    return EFI_VOLUME_CORRUPTED;
  }

  TableBytes = (UINTN)Hdr->EntryCount * sizeof (UI_IME_ENTRY);
  NeedBytes  = sizeof (UI_IME_HEADER) + TableBytes + (UINTN)Hdr->StringPoolBytes;
  if ((NeedBytes > DataSize) || (Data[NeedBytes - 1] != 0)) {
    FreePool (Data);
    return EFI_VOLUME_CORRUPTED;
  }

  Ime->DictBuf    = Data;
  Ime->DictSize   = DataSize;
  Ime->Entries    = (CONST UI_IME_ENTRY *)(Data + sizeof (UI_IME_HEADER));
  Ime->EntryCount = Hdr->EntryCount;
  Ime->Pool       = (CONST CHAR8 *)(Data + sizeof (UI_IME_HEADER) + TableBytes);
  Ime->PoolSize   = Hdr->StringPoolBytes;
  Ime->Loaded     = TRUE;
  Ime->Enabled    = FALSE;

  return EFI_SUCCESS;
}

VOID
UiImeFree (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if (Ime == NULL) {
    return;
  }

  if (Ime->DictBuf != NULL) {
    FreePool (Ime->DictBuf);
  }

  ZeroMem (Ime, sizeof (*Ime));
}

VOID
UiImeResetPreedit (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if (Ime == NULL) {
    return;
  }

  Ime->Preedit[0] = '\0';
  Ime->PreeditLen = 0;
  Ime->CandCount  = 0;
  Ime->PageStart  = 0;
}

VOID
UiImeToggle (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if (Ime == NULL) {
    return;
  }

  Ime->Enabled = !Ime->Enabled;
  UiImeResetPreedit (Ime);
}

VOID
UiImeRebuildCandidates (
  IN OUT UI_IME_STATE  *Ime
  )
{
  INTN   Idx;
  UINTN  PrefixHits;
  UINTN  SplitLen;

  if (Ime == NULL) {
    return;
  }

  Ime->CandCount = 0;
  Ime->PageStart = 0;

  if (!Ime->Loaded || (Ime->PreeditLen == 0)) {
    return;
  }

  // 1. Exact match for full preedit (phrases + all frequency-sorted characters)
  Idx = FindLowerBound (Ime, Ime->Preedit, Ime->PreeditLen);
  if ((Idx >= 0) && (Idx < (INTN)Ime->EntryCount)) {
    CONST UI_IME_ENTRY  *E = &Ime->Entries[Idx];
    if ((E->KeyOffset + E->KeyLen < Ime->PoolSize) &&
        (CompareKeyRange (Ime->Pool + E->KeyOffset, E->KeyLen, Ime->Preedit, Ime->PreeditLen) == 0))
    {
      AddCandidatesFromEntry (Ime, E, Ime->PreeditLen, UI_IME_MAX_CANDS);
      Idx++;
    }
  }

  // 2. Prefix completion (phrases and longer syllables starting with Preedit)
  PrefixHits = 0;
  while ((Idx >= 0) && (Idx < (INTN)Ime->EntryCount) &&
         (PrefixHits < 16) && (Ime->CandCount < UI_IME_MAX_CANDS))
  {
    CONST UI_IME_ENTRY  *E = &Ime->Entries[Idx];
    CONST CHAR8         *K;
    if (E->KeyOffset + E->KeyLen >= Ime->PoolSize) {
      break;
    }

    K = Ime->Pool + E->KeyOffset;
    if ((E->KeyLen < Ime->PreeditLen) || (CompareMem (K, Ime->Preedit, Ime->PreeditLen) != 0)) {
      break;
    }

    AddCandidatesFromEntry (Ime, E, Ime->PreeditLen, (E->Flags & 1U) ? 2 : 1);
    PrefixHits++;
    Idx++;
  }

  // 3. Longest-prefix syllable segmentation fallback for multi-syllable un-listed phrases
  if (Ime->CandCount < UI_IME_PAGE_SIZE) {
    for (SplitLen = (Ime->PreeditLen > 1) ? (Ime->PreeditLen - 1) : 0;
         (SplitLen >= 1) && (Ime->CandCount < UI_IME_MAX_CANDS);
         SplitLen--)
    {
      INTN  SubIdx = FindLowerBound (Ime, Ime->Preedit, SplitLen);
      if ((SubIdx >= 0) && (SubIdx < (INTN)Ime->EntryCount)) {
        CONST UI_IME_ENTRY  *E = &Ime->Entries[SubIdx];
        if ((E->KeyOffset + E->KeyLen < Ime->PoolSize) &&
            (CompareKeyRange (Ime->Pool + E->KeyOffset, E->KeyLen, Ime->Preedit, SplitLen) == 0))
        {
          AddCandidatesFromEntry (Ime, E, SplitLen, 12);
          break;
        }
      }
    }
  }
}

BOOLEAN
UiImePushChar (
  IN OUT UI_IME_STATE  *Ime,
  IN     CHAR8         Ch
  )
{
  if ((Ime == NULL) || !Ime->Loaded || !Ime->Enabled) {
    return FALSE;
  }

  if ((Ch < 'a') || (Ch > 'z')) {
    return FALSE;
  }

  if (Ime->PreeditLen >= UI_IME_MAX_PREEDIT) {
    return TRUE;
  }

  Ime->Preedit[Ime->PreeditLen++] = Ch;
  Ime->Preedit[Ime->PreeditLen]   = '\0';
  UiImeRebuildCandidates (Ime);
  return TRUE;
}

BOOLEAN
UiImeBackspace (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if ((Ime == NULL) || (Ime->PreeditLen == 0)) {
    return FALSE;
  }

  Ime->PreeditLen--;
  Ime->Preedit[Ime->PreeditLen] = '\0';
  UiImeRebuildCandidates (Ime);
  return TRUE;
}

STATIC
BOOLEAN
InsertBytesAtCursor (
  IN OUT CHAR8        *InputBuf,
  IN OUT UINTN        *InputLen,
  IN OUT UINTN        *CursorPos,
  IN     UINTN        InputBufSize,
  IN     CONST CHAR8  *Bytes,
  IN     UINTN        InsertLen
  )
{
  UINTN  Pos;
  UINTN  Tail;

  if ((InputBuf == NULL) || (InputLen == NULL) || (CursorPos == NULL) || (Bytes == NULL)) {
    return FALSE;
  }

  if ((*InputLen + InsertLen) >= InputBufSize) {
    return FALSE;
  }

  Pos  = (*CursorPos <= *InputLen) ? *CursorPos : *InputLen;
  Tail = *InputLen - Pos;
  if (Tail > 0) {
    CopyMem (InputBuf + Pos + InsertLen, InputBuf + Pos, Tail);
  }

  if (InsertLen > 0) {
    CopyMem (InputBuf + Pos, Bytes, InsertLen);
  }

  *InputLen           += InsertLen;
  *CursorPos           = Pos + InsertLen;
  InputBuf[*InputLen]  = '\0';
  return TRUE;
}

BOOLEAN
UiImeCommitCandidate (
  IN OUT UI_IME_STATE  *Ime,
  IN     UINTN         CandIdx,
  IN OUT CHAR8         *InputBuf,
  IN OUT UINTN         *InputLen,
  IN OUT UINTN         *CursorPos,
  IN     UINTN         InputBufSize
  )
{
  CONST CHAR8  *Cand;
  UINTN        CandLen;
  UINTN        Consume;
  UINTN        Remain;

  if ((Ime == NULL) || (InputBuf == NULL) || (InputLen == NULL) || (CursorPos == NULL) || (CandIdx >= Ime->CandCount)) {
    return FALSE;
  }

  Cand    = Ime->Cands[CandIdx];
  CandLen = AsciiStrLen (Cand);
  if (!InsertBytesAtCursor (InputBuf, InputLen, CursorPos, InputBufSize, Cand, CandLen)) {
    return FALSE;
  }

  Consume = (UINTN)Ime->CandConsumeLen[CandIdx];
  if ((Consume == 0) || (Consume >= Ime->PreeditLen)) {
    UiImeResetPreedit (Ime);
  } else {
    Remain = Ime->PreeditLen - Consume;
    CopyMem (Ime->Preedit, Ime->Preedit + Consume, Remain);
    Ime->PreeditLen          = Remain;
    Ime->Preedit[Remain]     = '\0';
    UiImeRebuildCandidates (Ime);
  }

  return TRUE;
}

BOOLEAN
UiImeCommitRawPreedit (
  IN OUT UI_IME_STATE  *Ime,
  IN OUT CHAR8         *InputBuf,
  IN OUT UINTN         *InputLen,
  IN OUT UINTN         *CursorPos,
  IN     UINTN         InputBufSize
  )
{
  if ((Ime == NULL) || (InputBuf == NULL) || (InputLen == NULL) || (CursorPos == NULL) || (Ime->PreeditLen == 0)) {
    return FALSE;
  }

  if (!InsertBytesAtCursor (InputBuf, InputLen, CursorPos, InputBufSize, Ime->Preedit, Ime->PreeditLen)) {
    UiImeResetPreedit (Ime);
    return FALSE;
  }

  UiImeResetPreedit (Ime);
  return TRUE;
}

VOID
UiImePagePrev (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if (Ime == NULL) {
    return;
  }

  if (Ime->PageStart >= UI_IME_PAGE_SIZE) {
    Ime->PageStart -= UI_IME_PAGE_SIZE;
  } else {
    Ime->PageStart = 0;
  }
}

VOID
UiImePageNext (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if (Ime == NULL) {
    return;
  }

  if (Ime->PageStart + UI_IME_PAGE_SIZE < Ime->CandCount) {
    Ime->PageStart += UI_IME_PAGE_SIZE;
  }
}

CONST CHAR8 *
UiImeMapChinesePunct (
  IN CHAR8  Ch
  )
{
  switch (Ch) {
    case ',': return "\xEF\xBC\x8C"; // ，
    case '.': return "\xE3\x80\x82"; // 。
    case '?': return "\xEF\xBC\x9F"; // ？
    case '!': return "\xEF\xBC\x81"; // ！
    case ':': return "\xEF\xBC\x9A"; // ：
    case ';': return "\xEF\xBC\x9B"; // ；
    default:  return NULL;
  }
}
