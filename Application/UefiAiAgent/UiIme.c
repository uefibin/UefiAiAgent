/** @file
  Native Pre-OS UEFI Chinese Pinyin IME engine (syllable segmentation,
  whole-sentence composition, initial-letter shorthand, MRU learning,
  smart pagination, and extended Chinese punctuation).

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
CONST UI_IME_ENTRY *
FindExactEntry (
  IN CONST UI_IME_STATE  *Ime,
  IN CONST CHAR8         *Target,
  IN UINTN               TargetLen
  )
{
  INTN                Idx;
  CONST UI_IME_ENTRY  *E;

  if ((Ime == NULL) || !Ime->Loaded || (TargetLen == 0)) {
    return NULL;
  }

  Idx = FindLowerBound (Ime, Target, TargetLen);
  if ((Idx < 0) || (Idx >= (INTN)Ime->EntryCount)) {
    return NULL;
  }

  E = &Ime->Entries[Idx];
  if ((E->KeyOffset >= Ime->PoolSize) || ((UINTN)E->KeyOffset + E->KeyLen >= Ime->PoolSize)) {
    return NULL;
  }

  if (CompareKeyRange (Ime->Pool + E->KeyOffset, E->KeyLen, Target, TargetLen) == 0) {
    return E;
  }

  return NULL;
}

STATIC
BOOLEAN
IsValidSyllableKey (
  IN CONST UI_IME_STATE  *Ime,
  IN CONST CHAR8         *Key,
  IN UINTN               Len
  )
{
  CONST UI_IME_ENTRY  *E;

  if ((Len == 0) || (Len > 6)) {
    return FALSE;
  }

  E = FindExactEntry (Ime, Key, Len);
  if (E == NULL) {
    return FALSE;
  }

  if ((E->Flags & UI_IME_FLAG_SYLLABLE) != 0) {
    return TRUE;
  }

  // Fallback compatibility with legacy v1 dictionaries lacking bit 1
  if (((E->Flags & UI_IME_FLAG_PHRASE) == 0) && ((E->Flags & UI_IME_FLAG_SHORTHAND) == 0) && (Len <= 6)) {
    return TRUE;
  }

  return FALSE;
}

STATIC
BOOLEAN
EntryFirstToken (
  IN  CONST UI_IME_STATE  *Ime,
  IN  CONST UI_IME_ENTRY  *Entry,
  OUT CONST CHAR8         **OutToken,
  OUT UINTN               *OutLen
  )
{
  CONST CHAR8  *Cur;
  CONST CHAR8  *PoolEnd;
  CONST CHAR8  *Start;

  if ((Entry == NULL) || (Entry->ValOffset >= Ime->PoolSize)) {
    return FALSE;
  }

  Cur     = Ime->Pool + Entry->ValOffset;
  PoolEnd = Ime->Pool + Ime->PoolSize;
  while ((Cur < PoolEnd) && (*Cur == ' ')) {
    Cur++;
  }

  if ((Cur >= PoolEnd) || (*Cur == '\0')) {
    return FALSE;
  }

  Start = Cur;
  while ((Cur < PoolEnd) && (*Cur != ' ') && (*Cur != '\0')) {
    Cur++;
  }

  if (Cur == Start) {
    return FALSE;
  }

  *OutToken = Start;
  *OutLen   = (UINTN)(Cur - Start);
  return TRUE;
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
  Ime->Cands[Ime->CandCount][Len]     = '\0';
  Ime->CandConsumeLen[Ime->CandCount] = (UINT8)ConsumeLen;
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

STATIC
VOID
MruRecord (
  IN OUT UI_IME_STATE  *Ime,
  IN     CONST CHAR8   *Key,
  IN     UINTN         KeyLen,
  IN     CONST CHAR8   *Word
  )
{
  UINTN            WordLen;
  UINTN            Idx;
  UINTN            FoundIdx;
  BOOLEAN          Found;
  UI_IME_MRU_ITEM  Tmp;

  if ((Ime == NULL) || (Key == NULL) || (Word == NULL) || (KeyLen == 0) || (KeyLen >= UI_IME_MRU_KEY_BYTES)) {
    return;
  }

  WordLen = AsciiStrLen (Word);
  if ((WordLen == 0) || (WordLen >= UI_IME_CAND_BYTES)) {
    return;
  }

  Found    = FALSE;
  FoundIdx = 0;
  for (Idx = 0; Idx < Ime->MruCount; Idx++) {
    if ((AsciiStrLen (Ime->Mru[Idx].Key) == KeyLen) &&
        (CompareMem (Ime->Mru[Idx].Key, Key, KeyLen) == 0) &&
        (AsciiStrCmp (Ime->Mru[Idx].Word, Word) == 0))
    {
      Found    = TRUE;
      FoundIdx = Idx;
      break;
    }
  }

  if (Found) {
    if (FoundIdx == 0) {
      return;
    }

    Tmp = Ime->Mru[FoundIdx];
    for (Idx = FoundIdx; Idx > 0; Idx--) {
      Ime->Mru[Idx] = Ime->Mru[Idx - 1];
    }

    Ime->Mru[0] = Tmp;
    return;
  }

  if (Ime->MruCount < UI_IME_MRU_MAX) {
    Ime->MruCount++;
  }

  for (Idx = Ime->MruCount - 1; Idx > 0; Idx--) {
    Ime->Mru[Idx] = Ime->Mru[Idx - 1];
  }

  ZeroMem (&Ime->Mru[0], sizeof (Ime->Mru[0]));
  CopyMem (Ime->Mru[0].Key, Key, KeyLen);
  Ime->Mru[0].Key[KeyLen] = '\0';
  CopyMem (Ime->Mru[0].Word, Word, WordLen);
  Ime->Mru[0].Word[WordLen] = '\0';
}

STATIC
VOID
AddMruCandidates (
  IN OUT UI_IME_STATE  *Ime,
  IN     CONST CHAR8   *Key,
  IN     UINTN         KeyLen,
  IN     UINTN         ConsumeLen,
  IN     UINTN         MaxAdd
  )
{
  UINTN  Idx;
  UINTN  Added = 0;

  if ((KeyLen == 0) || (KeyLen >= UI_IME_MRU_KEY_BYTES)) {
    return;
  }

  for (Idx = 0; (Idx < Ime->MruCount) && (Added < MaxAdd) && (Ime->CandCount < UI_IME_MAX_CANDS); Idx++) {
    if ((AsciiStrLen (Ime->Mru[Idx].Key) == KeyLen) && (CompareMem (Ime->Mru[Idx].Key, Key, KeyLen) == 0)) {
      UINTN  Prev = Ime->CandCount;
      AddCandidateToken (Ime, Ime->Mru[Idx].Word, AsciiStrLen (Ime->Mru[Idx].Word), ConsumeLen);
      if (Ime->CandCount > Prev) {
        Added++;
      }
    }
  }
}

STATIC
BOOLEAN
MruTopWord (
  IN  CONST UI_IME_STATE  *Ime,
  IN  CONST CHAR8         *Key,
  IN  UINTN               KeyLen,
  OUT CONST CHAR8         **OutWord,
  OUT UINTN               *OutLen
  )
{
  UINTN  Idx;

  if ((KeyLen == 0) || (KeyLen >= UI_IME_MRU_KEY_BYTES)) {
    return FALSE;
  }

  for (Idx = 0; Idx < Ime->MruCount; Idx++) {
    if ((AsciiStrLen (Ime->Mru[Idx].Key) == KeyLen) && (CompareMem (Ime->Mru[Idx].Key, Key, KeyLen) == 0)) {
      *OutWord = Ime->Mru[Idx].Word;
      *OutLen  = AsciiStrLen (Ime->Mru[Idx].Word);
      return TRUE;
    }
  }

  return FALSE;
}

typedef struct {
  UINT8  Start;
  UINT8  End;
  BOOLEAN IsValid;
} UI_IME_SEG;

/**
  Segment a single contiguous lowercase chunk (no apostrophes) using DP
  that maximizes valid syllable coverage, then minimizes segment count.
**/
STATIC
UINTN
SegmentChunk (
  IN  CONST UI_IME_STATE  *Ime,
  IN  CONST CHAR8         *Chunk,
  IN  UINTN               BaseOff,
  IN  UINTN               Len,
  OUT UI_IME_SEG          *OutSegs,
  IN  UINTN               MaxSegs
  )
{
  INT32  DpCov[UI_IME_MAX_PREEDIT + 1];
  UINT8  DpCnt[UI_IME_MAX_PREEDIT + 1];
  UINT8  NextPos[UI_IME_MAX_PREEDIT + 1];
  UINT8  IsSyl[UI_IME_MAX_PREEDIT + 1];
  INTN   I;
  UINTN  Pos;
  UINTN  SegCount = 0;

  if (Len == 0) {
    return 0;
  }

  DpCov[Len]   = 0;
  DpCnt[Len]   = 0;
  NextPos[Len] = (UINT8)Len;
  IsSyl[Len]   = 0;

  for (I = (INTN)Len - 1; I >= 0; I--) {
    UINTN  L;
    INT32  BestCov;
    UINT8  BestCnt;
    UINT8  BestNext;
    UINT8  BestValid;

    // Default: treat single char as uncovered fragment
    BestCov   = DpCov[I + 1];
    BestCnt   = (UINT8)(DpCnt[I + 1] + 1);
    BestNext  = (UINT8)(I + 1);
    BestValid = 0;

    for (L = 6; L >= 1; L--) {
      if ((UINTN)I + L > Len) {
        continue;
      }

      if (IsValidSyllableKey (Ime, Chunk + I, L)) {
        INT32  CandCov = (INT32)L + DpCov[I + L];
        UINT8  CandCnt = (UINT8)(DpCnt[I + L] + 1);
        if ((CandCov > BestCov) ||
            ((CandCov == BestCov) && (CandCnt < BestCnt)) ||
            ((CandCov == BestCov) && (CandCnt == BestCnt) && (BestValid == 0)))
        {
          BestCov   = CandCov;
          BestCnt   = CandCnt;
          BestNext  = (UINT8)(I + L);
          BestValid = 1;
        }
      }
    }

    DpCov[I]   = BestCov;
    DpCnt[I]   = BestCnt;
    NextPos[I] = BestNext;
    IsSyl[I]   = BestValid;
  }

  Pos = 0;
  while ((Pos < Len) && (SegCount < MaxSegs)) {
    UINTN  Next = NextPos[Pos];
    if (Next <= Pos) {
      Next = Pos + 1;
    }

    OutSegs[SegCount].Start   = (UINT8)(BaseOff + Pos);
    OutSegs[SegCount].End     = (UINT8)(BaseOff + Next);
    OutSegs[SegCount].IsValid = (IsSyl[Pos] != 0);
    SegCount++;
    Pos = Next;
  }

  return SegCount;
}

/**
  Compose a whole-sentence candidate across >= 2 segmented syllables by greedily
  matching the longest phrase across 4/3/2 syllables (checking MRU first),
  falling back to the top MRU/dict character for each syllable.
**/
STATIC
BOOLEAN
ComposeSentenceCandidate (
  IN  CONST UI_IME_STATE  *Ime,
  IN  CONST CHAR8         *CleanKey,
  IN  CONST UI_IME_SEG    *Segs,
  IN  UINTN               SegCount,
  OUT CHAR8               *OutBuf,
  IN  UINTN               OutBufSize
  )
{
  UINTN  Idx;
  UINTN  OutLen = 0;
  UINTN  ValidCount = 0;

  if ((SegCount < 2) || (OutBuf == NULL) || (OutBufSize < 4)) {
    return FALSE;
  }

  for (Idx = 0; Idx < SegCount; Idx++) {
    if (Segs[Idx].IsValid) {
      ValidCount++;
    }
  }

  if (ValidCount < 2) {
    return FALSE;
  }

  OutBuf[0] = '\0';
  Idx       = 0;
  while (Idx < SegCount) {
    UINTN        Span;
    CONST CHAR8  *Tok    = NULL;
    UINTN        TokLen  = 0;
    UINTN        UsedSpan = 0;

    if (!Segs[Idx].IsValid) {
      return FALSE;
    }

    for (Span = 4; Span >= 2; Span--) {
      UINTN               Start;
      UINTN               End;
      UINTN               SubLen;
      CONST UI_IME_ENTRY  *E;

      if (Idx + Span > SegCount) {
        continue;
      }

      Start  = Segs[Idx].Start;
      End    = Segs[Idx + Span - 1].End;
      SubLen = End - Start;
      if (MruTopWord (Ime, CleanKey + Start, SubLen, &Tok, &TokLen)) {
        UsedSpan = Span;
        break;
      }

      E = FindExactEntry (Ime, CleanKey + Start, SubLen);
      if ((E != NULL) && ((E->Flags & UI_IME_FLAG_PHRASE) != 0) && EntryFirstToken (Ime, E, &Tok, &TokLen)) {
        UsedSpan = Span;
        break;
      }
    }

    if (UsedSpan == 0) {
      UINTN               Start  = Segs[Idx].Start;
      UINTN               SubLen = Segs[Idx].End - Start;
      CONST UI_IME_ENTRY  *E;

      if (MruTopWord (Ime, CleanKey + Start, SubLen, &Tok, &TokLen)) {
        UsedSpan = 1;
      } else {
        E = FindExactEntry (Ime, CleanKey + Start, SubLen);
        if ((E != NULL) && EntryFirstToken (Ime, E, &Tok, &TokLen)) {
          UsedSpan = 1;
        } else {
          return FALSE;
        }
      }
    }

    if ((OutLen + TokLen) >= OutBufSize) {
      break;
    }

    CopyMem (OutBuf + OutLen, Tok, TokLen);
    OutLen        += TokLen;
    OutBuf[OutLen] = '\0';
    Idx           += UsedSpan;
  }

  return (OutLen > 0);
}

STATIC
VOID
BuildCleanKeyAndMap (
  IN  CONST CHAR8  *Preedit,
  IN  UINTN        PreeditLen,
  OUT CHAR8        *CleanKey,
  OUT UINTN        *CleanLen,
  OUT UINT8        *RawEndMap
  )
{
  UINTN  I;
  UINTN  C = 0;

  RawEndMap[0] = 0;
  for (I = 0; I < PreeditLen; I++) {
    if (Preedit[I] == '\'') {
      RawEndMap[C] = (UINT8)(I + 1);
      continue;
    }

    CleanKey[C++] = Preedit[I];
    RawEndMap[C]  = (UINT8)(I + 1);
  }

  CleanKey[C] = '\0';
  *CleanLen   = C;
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

  Ime->DictBuf       = Data;
  Ime->DictSize      = DataSize;
  Ime->Entries       = (CONST UI_IME_ENTRY *)(Data + sizeof (UI_IME_HEADER));
  Ime->EntryCount    = Hdr->EntryCount;
  Ime->Pool          = (CONST CHAR8 *)(Data + sizeof (UI_IME_HEADER) + TableBytes);
  Ime->PoolSize      = Hdr->StringPoolBytes;
  Ime->Loaded        = TRUE;
  Ime->Enabled       = FALSE;
  Ime->VisibleOnPage = UI_IME_PAGE_SIZE;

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

  Ime->Preedit[0]     = '\0';
  Ime->PreeditLen     = 0;
  Ime->SegDisplay[0]  = '\0';
  Ime->CandCount      = 0;
  Ime->PageStart      = 0;
  Ime->SelectedInPage = 0;
  Ime->VisibleOnPage  = UI_IME_PAGE_SIZE;
  Ime->PageStackDepth = 0;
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
  CHAR8               CleanKey[UI_IME_MAX_PREEDIT + 1];
  UINT8               RawEndMap[UI_IME_MAX_PREEDIT + 1];
  UINTN               CleanLen = 0;
  UI_IME_SEG          Segs[UI_IME_MAX_PREEDIT];
  UINTN               SegCount = 0;
  UINTN               Pos;
  UINTN               DispLen = 0;
  UINTN               S;
  CONST UI_IME_ENTRY  *Exact;
  INTN                Idx;
  UINTN               PrefixHits;
  CHAR8               Sentence[UI_IME_CAND_BYTES];

  if (Ime == NULL) {
    return;
  }

  Ime->CandCount      = 0;
  Ime->PageStart      = 0;
  Ime->SelectedInPage = 0;
  Ime->VisibleOnPage  = UI_IME_PAGE_SIZE;
  Ime->PageStackDepth = 0;
  Ime->SegDisplay[0]  = '\0';

  if (!Ime->Loaded || (Ime->PreeditLen == 0)) {
    return;
  }

  BuildCleanKeyAndMap (Ime->Preedit, Ime->PreeditLen, CleanKey, &CleanLen, RawEndMap);
  if (CleanLen == 0) {
    return;
  }

  // Segment each explicit apostrophe-separated chunk
  Pos = 0;
  while (Pos < Ime->PreeditLen) {
    UINTN  ChunkStart = Pos;
    UINTN  ChunkCleanStart = 0;
    UINTN  I;
    UINTN  ChunkLen;

    while ((Pos < Ime->PreeditLen) && (Ime->Preedit[Pos] != '\'')) {
      Pos++;
    }

    ChunkLen = Pos - ChunkStart;
    if (ChunkLen > 0) {
      for (I = 0; I < ChunkStart; I++) {
        if (Ime->Preedit[I] != '\'') {
          ChunkCleanStart++;
        }
      }

      SegCount += SegmentChunk (
                    Ime,
                    CleanKey + ChunkCleanStart,
                    ChunkCleanStart,
                    ChunkLen,
                    Segs + SegCount,
                    UI_IME_MAX_PREEDIT - SegCount
                    );
    }

    if ((Pos < Ime->PreeditLen) && (Ime->Preedit[Pos] == '\'')) {
      Pos++;
    }
  }

  // 1. MRU entries matching full clean key
  AddMruCandidates (Ime, CleanKey, CleanLen, Ime->PreeditLen, 6);

  // 2. Exact match for full clean key (phrases, single chars, or shorthand)
  Exact = FindExactEntry (Ime, CleanKey, CleanLen);

  // Build readable SegDisplay (e.g. cha'kan'nei'cun); keep shorthand/unmatched raw (e.g. jcq)
  {
    BOOLEAN  HasValidSyl = FALSE;
    for (S = 0; S < SegCount; S++) {
      if (Segs[S].IsValid) {
        HasValidSyl = TRUE;
        break;
      }
    }

    if (!HasValidSyl || ((Exact != NULL) && ((Exact->Flags & UI_IME_FLAG_SHORTHAND) != 0))) {
      UINTN  CopyLen = (Ime->PreeditLen < sizeof (Ime->SegDisplay) - 1) ? Ime->PreeditLen : (sizeof (Ime->SegDisplay) - 1);
      CopyMem (Ime->SegDisplay, Ime->Preedit, CopyLen);
      Ime->SegDisplay[CopyLen] = '\0';
    } else {
      for (S = 0; S < SegCount; S++) {
        UINTN  SLen = Segs[S].End - Segs[S].Start;
        if ((S > 0) && (DispLen + 1 < sizeof (Ime->SegDisplay))) {
          Ime->SegDisplay[DispLen++] = '\'';
        }

        if (DispLen + SLen < sizeof (Ime->SegDisplay)) {
          CopyMem (Ime->SegDisplay + DispLen, CleanKey + Segs[S].Start, SLen);
          DispLen += SLen;
        }
      }

      Ime->SegDisplay[DispLen] = '\0';
    }
  }

  if (Exact != NULL) {
    AddCandidatesFromEntry (Ime, Exact, Ime->PreeditLen, UI_IME_MAX_CANDS);
  }

  // 3. Whole-sentence composition if segmented into >= 2 valid syllables
  if ((SegCount >= 2) && ComposeSentenceCandidate (Ime, CleanKey, Segs, SegCount, Sentence, sizeof (Sentence))) {
    AddCandidateToken (Ime, Sentence, AsciiStrLen (Sentence), Ime->PreeditLen);
  }

  // 4. Longest multi-syllable phrase prefixes along syllable boundaries
  if (SegCount >= 2) {
    UINTN  Span;
    UINTN  MaxSpan = (SegCount > 5) ? 4 : (SegCount - 1);
    for (Span = MaxSpan; (Span >= 2) && (Ime->CandCount < UI_IME_MAX_CANDS); Span--) {
      UINTN               EndClean = Segs[Span - 1].End;
      UINTN               Consume  = RawEndMap[EndClean];
      CONST UI_IME_ENTRY  *PrefE;

      AddMruCandidates (Ime, CleanKey, EndClean, Consume, 3);
      PrefE = FindExactEntry (Ime, CleanKey, EndClean);
      if ((PrefE != NULL) && ((PrefE->Flags & UI_IME_FLAG_PHRASE) != 0)) {
        AddCandidatesFromEntry (Ime, PrefE, Consume, 6);
      }
    }

    // 5. MRU + exact dict match for syllable 1 (char-by-char selection)
    if (Segs[0].IsValid && (Ime->CandCount < UI_IME_MAX_CANDS)) {
      UINTN               EndClean = Segs[0].End;
      UINTN               Consume  = RawEndMap[EndClean];
      CONST UI_IME_ENTRY  *Syl1;

      AddMruCandidates (Ime, CleanKey, EndClean, Consume, 4);
      Syl1 = FindExactEntry (Ime, CleanKey, EndClean);
      if (Syl1 != NULL) {
        AddCandidatesFromEntry (Ime, Syl1, Consume, 24);
      }
    }
  }

  // 6. Prefix completion fallback (e.g. "jic" -> phrase match)
  if ((SegCount <= 1) || (Ime->CandCount < UI_IME_PAGE_SIZE)) {
    Idx        = FindLowerBound (Ime, CleanKey, CleanLen);
    PrefixHits = 0;
    while ((Idx >= 0) && (Idx < (INTN)Ime->EntryCount) &&
           (PrefixHits < 20) && (Ime->CandCount < UI_IME_MAX_CANDS))
    {
      CONST UI_IME_ENTRY  *E = &Ime->Entries[Idx];
      CONST CHAR8         *K;

      if ((E->KeyOffset >= Ime->PoolSize) || ((UINTN)E->KeyOffset + E->KeyLen >= Ime->PoolSize)) {
        break;
      }

      K = Ime->Pool + E->KeyOffset;
      if ((E->KeyLen < CleanLen) || (CompareMem (K, CleanKey, CleanLen) != 0)) {
        break;
      }

      if (E->KeyLen > CleanLen) {
        AddCandidatesFromEntry (Ime, E, Ime->PreeditLen, (E->Flags & UI_IME_FLAG_PHRASE) ? 2 : 1);
        PrefixHits++;
      }

      Idx++;
    }
  }

  // 7. Longest-prefix fallback for partial non-segmented inputs
  if (Ime->CandCount < UI_IME_PAGE_SIZE) {
    UINTN  SplitLen;
    for (SplitLen = (CleanLen > 1) ? (CleanLen - 1) : 0;
         (SplitLen >= 1) && (Ime->CandCount < UI_IME_MAX_CANDS);
         SplitLen--)
    {
      CONST UI_IME_ENTRY  *SubE = FindExactEntry (Ime, CleanKey, SplitLen);
      if (SubE != NULL) {
        AddCandidatesFromEntry (Ime, SubE, RawEndMap[SplitLen], 12);
        break;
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

  if ((Ch >= 'a') && (Ch <= 'z')) {
    if (Ime->PreeditLen >= UI_IME_MAX_PREEDIT) {
      return TRUE;
    }

    Ime->Preedit[Ime->PreeditLen++] = Ch;
    Ime->Preedit[Ime->PreeditLen]   = '\0';
    UiImeRebuildCandidates (Ime);
    return TRUE;
  }

  if ((Ch == '\'') && (Ime->PreeditLen > 0) && (Ime->Preedit[Ime->PreeditLen - 1] != '\'')) {
    if (Ime->PreeditLen >= UI_IME_MAX_PREEDIT) {
      return TRUE;
    }

    Ime->Preedit[Ime->PreeditLen++] = Ch;
    Ime->Preedit[Ime->PreeditLen]   = '\0';
    UiImeRebuildCandidates (Ime);
    return TRUE;
  }

  return FALSE;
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
  CHAR8        ConsumedKey[UI_IME_MAX_PREEDIT + 1];
  UINTN        ConsumedKeyLen = 0;
  UINTN        I;

  if ((Ime == NULL) || (InputBuf == NULL) || (InputLen == NULL) || (CursorPos == NULL) || (CandIdx >= Ime->CandCount)) {
    return FALSE;
  }

  Cand    = Ime->Cands[CandIdx];
  CandLen = AsciiStrLen (Cand);
  if (!InsertBytesAtCursor (InputBuf, InputLen, CursorPos, InputBufSize, Cand, CandLen)) {
    return FALSE;
  }

  Consume = (UINTN)Ime->CandConsumeLen[CandIdx];
  if ((Consume == 0) || (Consume > Ime->PreeditLen)) {
    Consume = Ime->PreeditLen;
  }

  for (I = 0; I < Consume; I++) {
    if (Ime->Preedit[I] != '\'') {
      ConsumedKey[ConsumedKeyLen++] = Ime->Preedit[I];
    }
  }

  ConsumedKey[ConsumedKeyLen] = '\0';
  if (ConsumedKeyLen > 0) {
    MruRecord (Ime, ConsumedKey, ConsumedKeyLen, Cand);
  }

  if (Consume >= Ime->PreeditLen) {
    UiImeResetPreedit (Ime);
  } else {
    Remain = Ime->PreeditLen - Consume;
    CopyMem (Ime->Preedit, Ime->Preedit + Consume, Remain);
    Ime->PreeditLen      = Remain;
    Ime->Preedit[Remain] = '\0';
    while ((Ime->PreeditLen > 0) && (Ime->Preedit[0] == '\'')) {
      Ime->PreeditLen--;
      CopyMem (Ime->Preedit, Ime->Preedit + 1, Ime->PreeditLen);
      Ime->Preedit[Ime->PreeditLen] = '\0';
    }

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
  CHAR8  Clean[UI_IME_MAX_PREEDIT + 1];
  UINTN  CleanLen = 0;
  UINTN  I;

  if ((Ime == NULL) || (InputBuf == NULL) || (InputLen == NULL) || (CursorPos == NULL) || (Ime->PreeditLen == 0)) {
    return FALSE;
  }

  for (I = 0; I < Ime->PreeditLen; I++) {
    if (Ime->Preedit[I] != '\'') {
      Clean[CleanLen++] = Ime->Preedit[I];
    }
  }

  Clean[CleanLen] = '\0';
  if (CleanLen == 0) {
    UiImeResetPreedit (Ime);
    return FALSE;
  }

  if (!InsertBytesAtCursor (InputBuf, InputLen, CursorPos, InputBufSize, Clean, CleanLen)) {
    UiImeResetPreedit (Ime);
    return FALSE;
  }

  UiImeResetPreedit (Ime);
  return TRUE;
}

VOID
UiImeMoveSelection (
  IN OUT UI_IME_STATE  *Ime,
  IN     INT32         Delta
  )
{
  UINTN  Vis;
  UINTN  Avail;

  if ((Ime == NULL) || (Ime->CandCount == 0) || (Delta == 0)) {
    return;
  }

  Vis = (Ime->VisibleOnPage > 0) ? Ime->VisibleOnPage : UI_IME_PAGE_SIZE;
  if (Ime->PageStart >= Ime->CandCount) {
    Ime->PageStart = 0;
  }

  Avail = Ime->CandCount - Ime->PageStart;
  if (Vis > Avail) {
    Vis = Avail;
  }

  if (Delta > 0) {
    if (Ime->SelectedInPage + 1 < Vis) {
      Ime->SelectedInPage++;
    } else if (Ime->PageStart + Vis < Ime->CandCount) {
      UiImePageNext (Ime);
    } else {
      Ime->SelectedInPage = 0;
    }
  } else {
    if (Ime->SelectedInPage > 0) {
      Ime->SelectedInPage--;
    } else if (Ime->PageStart > 0) {
      UiImePagePrev (Ime);
      Vis = (Ime->VisibleOnPage > 0) ? Ime->VisibleOnPage : UI_IME_PAGE_SIZE;
      Avail = (Ime->CandCount > Ime->PageStart) ? (Ime->CandCount - Ime->PageStart) : 0;
      if (Vis > Avail) {
        Vis = Avail;
      }

      Ime->SelectedInPage = (Vis > 0) ? (Vis - 1) : 0;
    }
  }
}

VOID
UiImePagePrev (
  IN OUT UI_IME_STATE  *Ime
  )
{
  if (Ime == NULL) {
    return;
  }

  if (Ime->PageStackDepth > 0) {
    Ime->PageStackDepth--;
    Ime->PageStart = Ime->PageStack[Ime->PageStackDepth];
  } else if (Ime->PageStart >= UI_IME_PAGE_SIZE) {
    Ime->PageStart -= UI_IME_PAGE_SIZE;
  } else {
    Ime->PageStart = 0;
  }

  Ime->SelectedInPage = 0;
}

VOID
UiImePageNext (
  IN OUT UI_IME_STATE  *Ime
  )
{
  UINTN  Step;

  if (Ime == NULL) {
    return;
  }

  Step = (Ime->VisibleOnPage > 0) ? Ime->VisibleOnPage : UI_IME_PAGE_SIZE;
  if (Ime->PageStart + Step < Ime->CandCount) {
    if (Ime->PageStackDepth < UI_IME_PAGE_STACK_MAX) {
      Ime->PageStack[Ime->PageStackDepth++] = Ime->PageStart;
    }

    Ime->PageStart     += Step;
    Ime->SelectedInPage = 0;
  }
}

CONST CHAR8 *
UiImeMapChinesePunctEx (
  IN OUT UI_IME_STATE  *Ime,
  IN     CHAR8         Ch
  )
{
  switch (Ch) {
    case ',':  return "\xEF\xBC\x8C"; // fullwidth comma
    case '.':  return "\xE3\x80\x82"; // ideographic full stop
    case '?':  return "\xEF\xBC\x9F"; // fullwidth question mark
    case '!':  return "\xEF\xBC\x81"; // fullwidth exclamation mark
    case ':':  return "\xEF\xBC\x9A"; // fullwidth colon
    case ';':  return "\xEF\xBC\x9B"; // fullwidth semicolon
    case '(':  return "\xEF\xBC\x88"; // fullwidth left paren
    case ')':  return "\xEF\xBC\x89"; // fullwidth right paren
    case '\\': return "\xE3\x80\x81"; // ideographic comma
    case '[':  return "\xE3\x80\x90"; // left black lenticular bracket
    case ']':  return "\xE3\x80\x91"; // right black lenticular bracket
    case '<':  return "\xE3\x80\x8A"; // left double angle bracket
    case '>':  return "\xE3\x80\x8B"; // right double angle bracket
    case '~':  return "\xEF\xBD\x9E"; // fullwidth tilde
    case '"':
      if (Ime != NULL) {
        BOOLEAN  Open = !Ime->QuoteOpen;
        Ime->QuoteOpen = Open;
        return Open ? "\xE2\x80\x9C" : "\xE2\x80\x9D"; // left / right double quote
      }

      return "\xE2\x80\x9C";
    default:   return NULL;
  }
}

CONST CHAR8 *
UiImeMapChinesePunct (
  IN CHAR8  Ch
  )
{
  return UiImeMapChinesePunctEx (NULL, Ch);
}
