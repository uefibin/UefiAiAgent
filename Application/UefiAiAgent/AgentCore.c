/** @file
  Agent ReAct loop, conversation window management, safety gate, and slash commands.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentCore.h"
#include "AgentTools.h"
#include "AgentJson.h"
#include "AgentPolicy.h"
#include "AgentHttp.h"
#include "AgentStrings.h"
#include <Guid/FileInfo.h>

#define AGENT_MAX_TOOL_HISTORY_BYTES   4096
#define AGENT_COMPACT_HEADER           "[COMPACTED CONVERSATION CONTEXT]"
#define AGENT_COMPACT_FOOTER           "[END COMPACTED CONTEXT]"

STATIC
UINT64
ComputeToolCallHash (
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *ArgsJson
  )
{
  UINT64       Hash = 14695981039346656037ULL;
  CONST CHAR8  *P;

  if (ToolName != NULL) {
    for (P = ToolName; *P != '\0'; P++) {
      Hash ^= (UINT64)(UINT8)*P;
      Hash *= 1099511628211ULL;
    }
  }

  Hash ^= (UINT64)'\n';
  Hash *= 1099511628211ULL;
  if (ArgsJson != NULL) {
    for (P = ArgsJson; *P != '\0'; P++) {
      if ((*P == ' ') || (*P == '\t') || (*P == '\r') || (*P == '\n')) {
        continue;
      }

      Hash ^= (UINT64)(UINT8)*P;
      Hash *= 1099511628211ULL;
    }
  }

  return Hash;
}

STATIC
VOID
ClearLoopGuardOtherHashes (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     UINT64          KeepHash
  )
{
  AGENT_CALL_RECORD  Kept[AGENT_LOOP_RING_SIZE];
  UINTN              KeptCnt = 0;
  UINTN              Step;

  ZeroMem (Kept, sizeof (Kept));
  for (Step = Ctx->RecentCallCount; Step > 0; Step--) {
    UINTN  Idx = (Ctx->RecentCallWrite + AGENT_LOOP_RING_SIZE - Step) % AGENT_LOOP_RING_SIZE;
    if (Ctx->RecentCalls[Idx].Hash == KeepHash) {
      Kept[KeptCnt++] = Ctx->RecentCalls[Idx];
    }
  }

  ZeroMem (Ctx->RecentCalls, sizeof (Ctx->RecentCalls));
  if (KeptCnt > 0) {
    CopyMem (Ctx->RecentCalls, Kept, KeptCnt * sizeof (AGENT_CALL_RECORD));
  }

  Ctx->RecentCallCount = KeptCnt;
  Ctx->RecentCallWrite = KeptCnt % AGENT_LOOP_RING_SIZE;
}

STATIC
BOOLEAN
CheckAndRecordLoopGuard (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     CONST CHAR8     *ToolName,
  IN     CONST CHAR8     *ArgsJson,
  IN     BOOLEAN         RecordNow,
  IN     BOOLEAN         HadError,
  IN     BOOLEAN         MutatedState
  )
{
  UINT64  H = ComputeToolCallHash (ToolName, ArgsJson);
  UINTN   MatchesAny = 0;
  UINTN   ConsecAny  = 0;
  UINTN   ConsecErr  = 0;
  UINTN   Step;

  if (!RecordNow) {
    for (Step = 0; Step < Ctx->RecentCallCount; Step++) {
      UINTN  Idx = (Ctx->RecentCallWrite + AGENT_LOOP_RING_SIZE - 1U - Step) % AGENT_LOOP_RING_SIZE;
      if (Ctx->RecentCalls[Idx].Hash == H) {
        MatchesAny++;
        if (Step == ConsecAny) {
          ConsecAny++;
        }

        if ((Step == ConsecErr) && Ctx->RecentCalls[Idx].HadError) {
          ConsecErr++;
        }
      }
    }

    return (ConsecErr >= 2U) || (ConsecAny >= 3U) || (MatchesAny >= 5U);
  }

  if (MutatedState && !HadError) {
    ClearLoopGuardOtherHashes (Ctx, H);
  }

  Ctx->RecentCalls[Ctx->RecentCallWrite].Hash     = H;
  Ctx->RecentCalls[Ctx->RecentCallWrite].HadError = HadError;
  Ctx->RecentCallWrite = (Ctx->RecentCallWrite + 1U) % AGENT_LOOP_RING_SIZE;
  if (Ctx->RecentCallCount < AGENT_LOOP_RING_SIZE) {
    Ctx->RecentCallCount++;
  }

  return FALSE;
}

STATIC
VOID
LoadRulesMemoryAndSkills (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  VOID               *Buf  = NULL;
  UINTN              Size  = 0;
  EFI_FILE_PROTOCOL  *Root = NULL;
  EFI_FILE_PROTOCOL  *Dir  = NULL;

  if (Ctx->RulesText != NULL) {
    FreePool (Ctx->RulesText);
    Ctx->RulesText = NULL;
  }

  if (Ctx->MemoryText != NULL) {
    FreePool (Ctx->MemoryText);
    Ctx->MemoryText = NULL;
  }

  Ctx->SkillCount = 0;

  if (!EFI_ERROR (AgentReadFileFromEsp (AGENT_RULES_PATH, 4096U, &Buf, &Size)) && (Buf != NULL) && (Size > 0)) {
    Ctx->RulesText = (CHAR8 *)Buf;
  } else if (Buf != NULL) {
    FreePool (Buf);
  }

  Buf  = NULL;
  Size = 0;
  if (!EFI_ERROR (AgentReadFileFromEsp (AGENT_MEMORY_PATH, 4096U, &Buf, &Size)) && (Buf != NULL) && (Size > 0)) {
    Ctx->MemoryText = (CHAR8 *)Buf;
  } else if (Buf != NULL) {
    FreePool (Buf);
  }

  if (!EFI_ERROR (AgentOpenEspRoot (&Root)) && (Root != NULL)) {
    if (!EFI_ERROR (Root->Open (Root, &Dir, AGENT_SKILLS_DIR, EFI_FILE_MODE_READ, 0)) && (Dir != NULL)) {
      UINTN          InfoSz = sizeof (EFI_FILE_INFO) + 256;
      EFI_FILE_INFO  *Info  = AllocateZeroPool (InfoSz);
      if (Info != NULL) {
        while (Ctx->SkillCount < 16) {
          UINTN  ReadSz = InfoSz;
          if (EFI_ERROR (Dir->Read (Dir, &ReadSz, Info)) || (ReadSz == 0)) {
            break;
          }

          if (((Info->Attribute & EFI_FILE_DIRECTORY) == 0) &&
              (StrCmp (Info->FileName, L".") != 0) &&
              (StrCmp (Info->FileName, L"..") != 0))
          {
            CHAR8  *NameUtf8 = NULL;
            if (!EFI_ERROR (AgentUcs2ToUtf8 (Info->FileName, &NameUtf8)) && (NameUtf8 != NULL)) {
              UINTN  Len = AsciiStrLen (NameUtf8);
              if (Len >= sizeof (Ctx->SkillNames[0])) {
                Len = sizeof (Ctx->SkillNames[0]) - 1;
              }

              CopyMem (Ctx->SkillNames[Ctx->SkillCount], NameUtf8, Len);
              Ctx->SkillNames[Ctx->SkillCount][Len] = '\0';
              Ctx->SkillCount++;
              FreePool (NameUtf8);
            }
          }
        }

        FreePool (Info);
      }

      Dir->Close (Dir);
    }

    Root->Close (Root);
  }
}

STATIC
VOID
RebuildEffectiveSystemPrompt (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  AGENT_STRBUF  Buf;

  if ((Ctx == NULL) || (Ctx->HistoryCount == 0)) {
    return;
  }

  if (EFI_ERROR (AgentStrBufInit (&Buf, 1536))) {
    return;
  }

  AgentStrBufAppend (&Buf, Ctx->Config.SystemPrompt);
  if ((Ctx->RulesText != NULL) && (Ctx->RulesText[0] != '\0')) {
    AgentStrBufAppend (&Buf, "\n\n[LOCAL RULES (\\EFI\\AiAgent\\rules.md)]\n");
    AgentStrBufAppend (&Buf, Ctx->RulesText);
  }

  if ((Ctx->MemoryText != NULL) && (Ctx->MemoryText[0] != '\0')) {
    AgentStrBufAppend (&Buf, "\n\n[HARDWARE MEMORY (\\EFI\\AiAgent\\memory.md)]\n");
    AgentStrBufAppend (&Buf, Ctx->MemoryText);
  }

  if (Ctx->SkillCount > 0) {
    UINTN  Idx;
    AgentStrBufAppend (&Buf, "\n\n[AVAILABLE PLAYBOOKS IN \\EFI\\AiAgent\\skills\\]\n");
    for (Idx = 0; Idx < Ctx->SkillCount; Idx++) {
      AgentStrBufAppendFmt (&Buf, "- %a (read with fs_read if relevant)\n", Ctx->SkillNames[Idx]);
    }
  }

  if (AgentPlanCount () > 0) {
    AgentStrBufAppend (&Buf, "\n\n[ACTIVE TASK PLAN]\n");
    AgentPlanFormat (&Buf);
  }

  if (Ctx->History[0].Content != NULL) {
    FreePool (Ctx->History[0].Content);
  }

  Ctx->History[0].Content = Buf.Data;
}

typedef struct {
  CONST CHAR8  *Model;
  BOOLEAN      ReasonStarted;
  BOOLEAN      ContentStarted;
  UINTN        LastReasonLen;
  UINTN        LastContentLen;
  UINTN        Tick;
  EFI_EVENT    RenderTimer;
  BOOLEAN      RenderTimerArmed;
} STREAM_UI_CTX;

STATIC
VOID
EFIAPI
OnLlmStreamDelta (
  IN BOOLEAN      IsReasoning,
  IN CONST CHAR8  *FullTextSoFar,
  IN VOID         *Context
  )
{
  STREAM_UI_CTX  *S = (STREAM_UI_CTX *)Context;
  UINTN          CurLen;
  BOOLEAN        FirstChunk;
  BOOLEAN        TimerElapsed = FALSE;
  BOOLEAN        ShouldDraw   = FALSE;

  if ((S == NULL) || (FullTextSoFar == NULL)) {
    return;
  }

  CurLen = AsciiStrLen (FullTextSoFar);
  S->Tick++;
  FirstChunk = IsReasoning ? !S->ReasonStarted : !S->ContentStarted;

  if (!FirstChunk) {
    if (S->RenderTimer != NULL) {
      TimerElapsed = !S->RenderTimerArmed || !EFI_ERROR (gBS->CheckEvent (S->RenderTimer));
    } else {
      UINTN  PrevLen = IsReasoning ? S->LastReasonLen : S->LastContentLen;
      TimerElapsed = (CurLen >= PrevLen + 128U);
    }
  }

  if (IsReasoning) {
    if (!FirstChunk && AgentUiIsLastRoleCollapsed (MSG_REASONING)) {
      if (TimerElapsed) {
        CHAR8  StatusBuf[64];
        AsciiSPrint (StatusBuf, sizeof (StatusBuf), "Thinking... (%u B)", (UINT32)CurLen);
        AgentUiSetStatus (StatusBuf, TRUE);
        S->LastReasonLen = CurLen;
        if (S->RenderTimer != NULL) {
          gBS->SetTimer (S->RenderTimer, TimerRelative, 5000000ULL); /* 500ms while collapsed */
          S->RenderTimerArmed = TRUE;
        }

        AgentUiRender ();
      }

      return;
    }

    if (FirstChunk || TimerElapsed) {
      AgentUiUpdateLastMessage (MSG_REASONING, "THINKING", FullTextSoFar);
      S->ReasonStarted = TRUE;
      S->LastReasonLen = CurLen;
      ShouldDraw       = TRUE;
    }
  } else {
    if (FirstChunk || TimerElapsed) {
      AgentUiUpdateLastMessage (MSG_AI, (S->Model != NULL) ? S->Model : "AI", FullTextSoFar);
      S->ContentStarted = TRUE;
      S->LastContentLen = CurLen;
      ShouldDraw        = TRUE;
    }
  }

  if (ShouldDraw) {
    if (S->RenderTimer != NULL) {
      gBS->SetTimer (S->RenderTimer, TimerRelative, 2500000ULL); /* 250ms throttle */
      S->RenderTimerArmed = TRUE;
    }

    AgentUiRender ();
  }
}

STATIC
UINTN
GetContextMaxBytes (
  IN CONST AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Kb = (Ctx != NULL) ? (UINTN)Ctx->Config.ContextMaxKb : 256U;

  if (Kb < 8U) {
    Kb = 8U;
  }

  return Kb * 1024U;
}

STATIC
BOOLEAN
IsCompactedContextMsg (
  IN CONST LLM_MESSAGE  *Msg
  )
{
  if ((Msg == NULL) || (Msg->Role != LLM_ROLE_USER) || (Msg->Content == NULL)) {
    return FALSE;
  }

  return (AsciiStrnCmp (Msg->Content, AGENT_COMPACT_HEADER, AsciiStrLen (AGENT_COMPACT_HEADER)) == 0);
}

STATIC
UINTN
GetActiveHistoryStartIdx (
  IN CONST AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Idx;

  if ((Ctx == NULL) || (Ctx->HistoryCount <= 1)) {
    return 1;
  }

  for (Idx = Ctx->HistoryCount; Idx > 1; Idx--) {
    if (IsCompactedContextMsg (&Ctx->History[Idx - 1])) {
      return Idx - 1;
    }
  }

  return 1;
}

STATIC
INTN
CompareSessionTimeDesc (
  IN CONST AGENT_SESSION_SLOT_INFO  *A,
  IN CONST AGENT_SESSION_SLOT_INFO  *B,
  IN UINTN                          ActiveSlot
  )
{
  UINT64  Va;
  UINT64  Vb;

  Va = ((UINT64)A->Timestamp.Year << 40) |
       ((UINT64)A->Timestamp.Month << 32) |
       ((UINT64)A->Timestamp.Day << 24) |
       ((UINT64)A->Timestamp.Hour << 16) |
       ((UINT64)A->Timestamp.Minute << 8) |
       (UINT64)A->Timestamp.Second;
  Vb = ((UINT64)B->Timestamp.Year << 40) |
       ((UINT64)B->Timestamp.Month << 32) |
       ((UINT64)B->Timestamp.Day << 24) |
       ((UINT64)B->Timestamp.Hour << 16) |
       ((UINT64)B->Timestamp.Minute << 8) |
       (UINT64)B->Timestamp.Second;

  if (Va != Vb) {
    return (Va > Vb) ? -1 : 1;
  }

  if (A->Slot == ActiveSlot) {
    return -1;
  }

  if (B->Slot == ActiveSlot) {
    return 1;
  }

  return (A->Slot < B->Slot) ? -1 : ((A->Slot > B->Slot) ? 1 : 0);
}

STATIC
VOID
SortSessionsNewestFirst (
  IN OUT AGENT_SESSION_SLOT_INFO  *Slots,
  IN     UINTN                    Count,
  IN     UINTN                    ActiveSlot
  )
{
  UINTN  I;
  UINTN  J;

  for (I = 1; I < Count; I++) {
    AGENT_SESSION_SLOT_INFO  Key = Slots[I];
    J = I;
    while ((J > 0) && (CompareSessionTimeDesc (&Key, &Slots[J - 1], ActiveSlot) < 0)) {
      Slots[J] = Slots[J - 1];
      J--;
    }

    Slots[J] = Key;
  }
}

STATIC
BOOLEAN
ParseSessionSlotArg (
  IN  CONST CHAR8  *Str,
  OUT UINTN        *OutSlot
  )
{
  UINTN  Val = 0;

  if ((Str == NULL) || (*Str == '\0') || (OutSlot == NULL)) {
    return FALSE;
  }

  while (*Str != '\0') {
    if ((*Str < '0') || (*Str > '9')) {
      return FALSE;
    }

    Val = Val * 10U + (UINTN)(*Str - '0');
    if (Val > AGENT_SESSION_MAX_SLOTS) {
      return FALSE;
    }

    Str++;
  }

  if ((Val < 1U) || (Val > AGENT_SESSION_MAX_SLOTS)) {
    return FALSE;
  }

  *OutSlot = Val - 1U;
  return TRUE;
}

STATIC
VOID
ResetCurrentSessionInMemory (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Idx;

  if (Ctx == NULL) {
    return;
  }

  for (Idx = 1; Idx < Ctx->HistoryCount; Idx++) {
    AgentLlmFreeMessage (&Ctx->History[Idx]);
  }

  Ctx->HistoryCount          = 1;
  Ctx->SessionTotalTokens    = 0;
  Ctx->CompactCount          = 0;
  Ctx->LastUserPrompt[0]     = '\0';
  Ctx->CustomSessionTitle[0] = '\0';
  Ctx->SessionExportPath[0]  = '\0';
  Ctx->RecentCallCount       = 0;
  Ctx->RecentCallWrite       = 0;
  ZeroMem (Ctx->RecentCalls, sizeof (Ctx->RecentCalls));
  AgentUiClearMessages ();
}

STATIC
LLM_MESSAGE *
BuildActiveLlmSlice (
  IN  CONST AGENT_CORE_CTX  *Ctx,
  OUT UINTN                 *OutCount
  )
{
  UINTN        ActiveStart;
  UINTN        Count;
  LLM_MESSAGE  *Slice;

  if ((Ctx == NULL) || (OutCount == NULL) || (Ctx->HistoryCount == 0)) {
    if (OutCount != NULL) {
      *OutCount = 0;
    }

    return NULL;
  }

  ActiveStart = GetActiveHistoryStartIdx (Ctx);
  Count       = 1U + ((Ctx->HistoryCount > ActiveStart) ? (Ctx->HistoryCount - ActiveStart) : 0U);
  Slice       = AllocateZeroPool (Count * sizeof (LLM_MESSAGE));
  if (Slice == NULL) {
    *OutCount = 0;
    return NULL;
  }

  Slice[0] = Ctx->History[0];
  if (Count > 1U) {
    CopyMem (&Slice[1], &Ctx->History[ActiveStart], (Count - 1U) * sizeof (LLM_MESSAGE));
  }

  *OutCount = Count;
  return Slice;
}

STATIC
VOID
CopyAsciiSafeCore (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST CHAR8  *Src
  )
{
  UINTN  Len;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }

  if (Src == NULL) {
    Dst[0] = '\0';
    return;
  }

  Len = AgentUtf8SafeTruncLen (Src, DstSize - 1);

  if (Len > 0) {
    CopyMem (Dst, Src, Len);
  }

  Dst[Len] = '\0';
}

STATIC
VOID
DropHistoryRange (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     UINTN           StartIdx,
  IN     UINTN           DropCount
  )
{
  UINTN  Idx;

  if ((Ctx == NULL) || (StartIdx >= Ctx->HistoryCount) || (DropCount == 0)) {
    return;
  }

  if (StartIdx + DropCount > Ctx->HistoryCount) {
    DropCount = Ctx->HistoryCount - StartIdx;
  }

  for (Idx = 0; Idx < DropCount; Idx++) {
    AgentLlmFreeMessage (&Ctx->History[StartIdx + Idx]);
  }

  for (Idx = StartIdx; Idx + DropCount < Ctx->HistoryCount; Idx++) {
    Ctx->History[Idx] = Ctx->History[Idx + DropCount];
  }

  Ctx->HistoryCount -= DropCount;
  ZeroMem (&Ctx->History[Ctx->HistoryCount], DropCount * sizeof (LLM_MESSAGE));
}

STATIC
VOID
EvictOldestAtomicGroup (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Start;
  UINTN  End;

  if ((Ctx == NULL) || (Ctx->HistoryCount <= 2)) {
    return;
  }

  // If consecutive user messages exist at the front, drop the older one cleanly.
  if ((Ctx->History[1].Role == LLM_ROLE_USER) && (Ctx->History[2].Role == LLM_ROLE_USER)) {
    DropHistoryRange (Ctx, 1, 1);
    return;
  }

  // Keep index 0 (system prompt) and History[1] (earliest active user turn) if possible,
  // and evict only the single oldest assistant+tool_calls atomic group.
  Start = (Ctx->History[1].Role == LLM_ROLE_USER) ? 2 : 1;
  if ((Start == Ctx->HistoryCount - 1) && (Ctx->History[Start].Role == LLM_ROLE_USER)) {
    return;
  }

  End = Start + 1;
  if ((Ctx->History[Start].Role == LLM_ROLE_ASSISTANT) &&
      (Ctx->History[Start].ToolCallCount > 0))
  {
    while ((End < Ctx->HistoryCount) && (Ctx->History[End].Role == LLM_ROLE_TOOL)) {
      End++;
    }
  }

  // Never leave an orphaned tool message at Start.
  while ((End < Ctx->HistoryCount) && (Ctx->History[End].Role == LLM_ROLE_TOOL)) {
    End++;
  }

  if ((Start == 2) && (End < Ctx->HistoryCount) && (Ctx->History[End].Role == LLM_ROLE_USER)) {
    DropHistoryRange (Ctx, 1, End - 1);
    return;
  }

  DropHistoryRange (Ctx, Start, End - Start);
}

STATIC
VOID
EvictOldestActiveGroup (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  ActiveStart;
  UINTN  Start;
  UINTN  End;

  if ((Ctx == NULL) || (Ctx->HistoryCount <= 2)) {
    return;
  }

  ActiveStart = GetActiveHistoryStartIdx (Ctx);
  if (Ctx->HistoryCount <= ActiveStart + 1U) {
    return;
  }

  if (IsCompactedContextMsg (&Ctx->History[ActiveStart]) || (Ctx->History[ActiveStart].Role == LLM_ROLE_USER)) {
    Start = ActiveStart + 1U;
  } else {
    Start = ActiveStart;
  }

  if ((Start >= Ctx->HistoryCount) ||
      ((Start == Ctx->HistoryCount - 1U) && (Ctx->History[Start].Role == LLM_ROLE_USER)))
  {
    return;
  }

  End = Start + 1U;
  if ((Ctx->History[Start].Role == LLM_ROLE_ASSISTANT) &&
      (Ctx->History[Start].ToolCallCount > 0))
  {
    while ((End < Ctx->HistoryCount) && (Ctx->History[End].Role == LLM_ROLE_TOOL)) {
      End++;
    }
  }

  while ((End < Ctx->HistoryCount) && (Ctx->History[End].Role == LLM_ROLE_TOOL)) {
    End++;
  }

  if ((Start == ActiveStart + 1U) &&
      !IsCompactedContextMsg (&Ctx->History[ActiveStart]) &&
      (End < Ctx->HistoryCount) &&
      (Ctx->History[End].Role == LLM_ROLE_USER))
  {
    DropHistoryRange (Ctx, ActiveStart, End - ActiveStart);
    return;
  }

  DropHistoryRange (Ctx, Start, End - Start);
}

STATIC
UINTN
ComputeHistoryTotalBytes (
  IN CONST AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Total = 0;
  UINTN  ActiveStart;
  UINTN  Idx;
  UINTN  TcIdx;

  if ((Ctx == NULL) || (Ctx->HistoryCount == 0)) {
    return 0;
  }

  ActiveStart = GetActiveHistoryStartIdx (Ctx);
  for (Idx = 0; Idx < Ctx->HistoryCount; Idx++) {
    CONST LLM_MESSAGE  *M;

    if ((Idx >= 1U) && (Idx < ActiveStart)) {
      continue;
    }

    M = &Ctx->History[Idx];
    if (M->Content != NULL) {
      Total += AsciiStrLen (M->Content);
    }

    if (M->ToolCalls != NULL) {
      for (TcIdx = 0; TcIdx < M->ToolCallCount; TcIdx++) {
        if (M->ToolCalls[TcIdx].ArgumentsJson != NULL) {
          Total += AsciiStrLen (M->ToolCalls[TcIdx].ArgumentsJson);
        }
      }
    }
  }

  return Total;
}

STATIC
VOID
SanitizeHistoryBeforeRequest (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Idx;
  UINTN  ToolCnt;

  if (Ctx == NULL) {
    return;
  }

  Idx = 1;
  while (Idx < Ctx->HistoryCount) {
    if (Ctx->History[Idx].Role == LLM_ROLE_TOOL) {
      // Orphaned tool result without a preceding assistant tool_calls message.
      DropHistoryRange (Ctx, Idx, 1);
      continue;
    }

    if ((Ctx->History[Idx].Role == LLM_ROLE_ASSISTANT) &&
        (Ctx->History[Idx].ToolCallCount > 0))
    {
      ToolCnt = 0;
      while ((Idx + 1 + ToolCnt < Ctx->HistoryCount) &&
             (Ctx->History[Idx + 1 + ToolCnt].Role == LLM_ROLE_TOOL))
      {
        ToolCnt++;
      }

      if (ToolCnt < Ctx->History[Idx].ToolCallCount) {
        // Incomplete tool response chain: drop the assistant call and its partial tool messages.
        DropHistoryRange (Ctx, Idx, 1 + ToolCnt);
        continue;
      }

      Idx += 1 + ToolCnt;
      continue;
    }

    Idx++;
  }

  UINTN  MaxTotalBytes = GetContextMaxBytes (Ctx);

  while ((Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES - 4U) && (GetActiveHistoryStartIdx (Ctx) > 1U)) {
    UINTN  PrevCount = Ctx->HistoryCount;
    EvictOldestAtomicGroup (Ctx);
    if (Ctx->HistoryCount >= PrevCount) {
      break;
    }
  }

  while ((Ctx->HistoryCount > 2) && (ComputeHistoryTotalBytes (Ctx) > MaxTotalBytes)) {
    UINTN  PrevCount = Ctx->HistoryCount;
    EvictOldestActiveGroup (Ctx);
    if (Ctx->HistoryCount >= PrevCount) {
      break;
    }
  }
}

STATIC
VOID
AppendToolResultToUi (
  IN CONST CHAR8  *Title,
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *RawJson
  );

STATIC
VOID
EFIAPI
OnHttpStageUpdate (
  IN CONST CHAR8  *StageText,
  IN VOID         *Context
  );

STATIC
VOID
ReplayHistoryToUi (
  IN CONST AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Idx;
  UINTN  TcIdx;
  CHAR8  TitleBuf[96];

  AgentUiClearMessages ();
  for (Idx = 1; Idx < Ctx->HistoryCount; Idx++) {
    CONST LLM_MESSAGE  *M = &Ctx->History[Idx];
    if (M->Role == LLM_ROLE_USER) {
      if (IsCompactedContextMsg (M)) {
        AgentUiAppendMessage (MSG_SYSTEM, "COMPACTED CONTEXT", (M->Content != NULL) ? M->Content : "");
        AgentUiCollapseLastByRole (MSG_SYSTEM, 3);
      } else {
        AgentUiAppendMessage (MSG_USER, "YOU", (M->Content != NULL) ? M->Content : "");
      }
    } else if (M->Role == LLM_ROLE_ASSISTANT) {
      if ((M->Content != NULL) && (M->Content[0] != '\0')) {
        AgentUiAppendMessage (MSG_AI, Ctx->Config.Model, M->Content);
      }

      for (TcIdx = 0; TcIdx < M->ToolCallCount; TcIdx++) {
        CONST LLM_TOOL_CALL  *Tc = &M->ToolCalls[TcIdx];
        AsciiSPrint (TitleBuf, sizeof (TitleBuf), "CALL %a", (Tc->Name != NULL) ? Tc->Name : "?");
        if (AgentUiGetRawMode ()) {
          AgentUiAppendMessage (MSG_TOOL_CALL, TitleBuf, (Tc->ArgumentsJson != NULL) ? Tc->ArgumentsJson : "{}");
        } else {
          AGENT_STRBUF  PrettyArgs;
          if (!EFI_ERROR (AgentStrBufInit (&PrettyArgs, 128))) {
            AgentFormatToolArgsPretty (Tc->ArgumentsJson, &PrettyArgs);
            AgentUiAppendMessage (MSG_TOOL_CALL, TitleBuf, (PrettyArgs.Data != NULL) ? PrettyArgs.Data : "{}");
            AgentStrBufFree (&PrettyArgs);
          } else {
            AgentUiAppendMessage (MSG_TOOL_CALL, TitleBuf, (Tc->ArgumentsJson != NULL) ? Tc->ArgumentsJson : "{}");
          }
        }
      }
    } else if (M->Role == LLM_ROLE_TOOL) {
      AsciiSPrint (TitleBuf, sizeof (TitleBuf), "RESULT %a", (M->ToolName != NULL) ? M->ToolName : "?");
      AppendToolResultToUi (TitleBuf, M->ToolName, (M->Content != NULL) ? M->Content : "");
    }
  }
}

STATIC
VOID
SyncSessionsToUi (
  IN CONST AGENT_CORE_CTX  *Ctx
  )
{
  AGENT_SESSION_SLOT_INFO  Slots[AGENT_SESSION_MAX_SLOTS];
  UINTN                    SlotCount = 0;
  UINTN                    S;

  if (Ctx == NULL) {
    return;
  }

  for (S = 0; S < AGENT_SESSION_MAX_SLOTS; S++) {
    AGENT_SESSION_SLOT_INFO  Cur;
    if (!EFI_ERROR (AgentSessionGetSlotInfo (S, &Cur)) && Cur.Exists) {
      Slots[SlotCount++] = Cur;
    }
  }

  SortSessionsNewestFirst (Slots, SlotCount, Ctx->ActiveSessionSlot);
  AgentUiSetSessions (
    Slots,
    SlotCount,
    Ctx->ActiveSessionSlot,
    (Ctx->CustomSessionTitle[0] != '\0') ? Ctx->CustomSessionTitle : NULL
    );
}

STATIC
VOID
SaveSessionCheckpoint (
  IN CONST AGENT_CORE_CTX  *Ctx,
  IN BOOLEAN               SyncNvram
  )
{
  if ((Ctx == NULL) || (Ctx->HistoryCount <= 1)) {
    return;
  }

  (VOID)AgentSessionSaveSlotEx (
          Ctx->ActiveSessionSlot,
          Ctx->Config.Model,
          (Ctx->CustomSessionTitle[0] != '\0') ? Ctx->CustomSessionTitle : NULL,
          (UINT32)((Ctx->SessionTotalTokens > MAX_UINT32) ? MAX_UINT32 : Ctx->SessionTotalTokens),
          Ctx->History,
          Ctx->HistoryCount,
          SyncNvram,
          NULL,
          NULL,
          0
          );
  SyncSessionsToUi (Ctx);
}

STATIC
VOID
AutoSaveSessionIfNeeded (
  IN CONST AGENT_CORE_CTX  *Ctx
  )
{
  SaveSessionCheckpoint (Ctx, TRUE);
}

STATIC
BOOLEAN
CompactConversationHistory (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     CONST CHAR8     *FocusHint OPTIONAL,
  IN     BOOLEAN         UseLlm,
  IN     BOOLEAN         IsManual,
  OUT    CHAR8           *OutReport OPTIONAL,
  IN     UINTN           OutReportSize
  )
{
  UINTN         *GroupStart;
  UINTN         *GroupEnd;
  UINTN         *GroupBytes;
  UINTN         NumGroups = 0;
  UINTN         Idx;
  UINTN         FirstKeptGroup;
  UINTN         SplitIdx;
  UINTN         ActiveStart;
  UINTN         BeforeActiveCount;
  UINTN         AfterActiveCount;
  UINTN         BeforeBytes;
  UINTN         AfterBytes;
  UINTN         MaxBytes;
  UINTN         TargetTailBytes;
  UINTN         TailAcc;
  AGENT_STRBUF  Transcript;
  AGENT_STRBUF  PromptBuf;
  AGENT_STRBUF  LocalSum;
  CHAR8         *SummaryBody = NULL;
  CONST CHAR8   *ModeStr     = "Local";
  BOOLEAN       CanCallLlm;
  LLM_MESSAGE   NewMsg;

  if ((Ctx == NULL) || (Ctx->HistoryCount <= 2)) {
    return FALSE;
  }

  ActiveStart       = GetActiveHistoryStartIdx (Ctx);
  if (Ctx->HistoryCount <= ActiveStart + 1U) {
    return FALSE;
  }

  BeforeBytes       = ComputeHistoryTotalBytes (Ctx);
  BeforeActiveCount = Ctx->HistoryCount - ActiveStart;
  MaxBytes          = GetContextMaxBytes (Ctx);

  GroupStart = AllocateZeroPool (Ctx->HistoryCount * sizeof (UINTN));
  GroupEnd   = AllocateZeroPool (Ctx->HistoryCount * sizeof (UINTN));
  GroupBytes = AllocateZeroPool (Ctx->HistoryCount * sizeof (UINTN));
  if ((GroupStart == NULL) || (GroupEnd == NULL) || (GroupBytes == NULL)) {
    if (GroupStart != NULL) FreePool (GroupStart);
    if (GroupEnd != NULL) FreePool (GroupEnd);
    if (GroupBytes != NULL) FreePool (GroupBytes);
    return FALSE;
  }

  Idx = ActiveStart;
  while (Idx < Ctx->HistoryCount) {
    UINTN  End = Idx + 1;
    UINTN  Bytes = 0;
    UINTN  M;

    if ((Ctx->History[Idx].Role == LLM_ROLE_ASSISTANT) && (Ctx->History[Idx].ToolCallCount > 0)) {
      while ((End < Ctx->HistoryCount) && (Ctx->History[End].Role == LLM_ROLE_TOOL)) {
        End++;
      }
    }

    for (M = Idx; M < End; M++) {
      if (Ctx->History[M].Content != NULL) {
        Bytes += AsciiStrLen (Ctx->History[M].Content);
      }

      if (Ctx->History[M].ToolCalls != NULL) {
        UINTN  T;
        for (T = 0; T < Ctx->History[M].ToolCallCount; T++) {
          if (Ctx->History[M].ToolCalls[T].ArgumentsJson != NULL) {
            Bytes += AsciiStrLen (Ctx->History[M].ToolCalls[T].ArgumentsJson);
          }
        }
      }
    }

    GroupStart[NumGroups] = Idx;
    GroupEnd[NumGroups]   = End;
    GroupBytes[NumGroups] = Bytes;
    NumGroups++;
    Idx = End;
  }

  if (NumGroups < 2) {
    FreePool (GroupStart);
    FreePool (GroupEnd);
    FreePool (GroupBytes);
    return FALSE;
  }

  if (FocusHint != NULL) {
    FirstKeptGroup = NumGroups - 1;
  } else if (IsManual) {
    TargetTailBytes = (BeforeBytes * 20U) / 100U;
    if (TargetTailBytes > 6144U) {
      TargetTailBytes = 6144U;
    }

    TailAcc        = 0;
    FirstKeptGroup = NumGroups;
    while ((FirstKeptGroup > 1) && ((NumGroups - FirstKeptGroup) < 2U)) {
      UINTN  Cand = FirstKeptGroup - 1;
      if ((FirstKeptGroup < NumGroups) && (TailAcc + GroupBytes[Cand] > TargetTailBytes)) {
        break;
      }

      TailAcc       += GroupBytes[Cand];
      FirstKeptGroup = Cand;
    }

    if (FirstKeptGroup == 0) {
      FirstKeptGroup = 1;
    }
  } else {
    UINTN  BaseBytes = (BeforeBytes < MaxBytes) ? BeforeBytes : MaxBytes;
    TargetTailBytes  = (BaseBytes * 25U) / 100U;
    if (TargetTailBytes > 12288U) {
      TargetTailBytes = 12288U;
    }

    TailAcc        = 0;
    FirstKeptGroup = NumGroups;
    while (FirstKeptGroup > 1) {
      UINTN  Cand = FirstKeptGroup - 1;
      if ((FirstKeptGroup < NumGroups) && (TailAcc + GroupBytes[Cand] > TargetTailBytes)) {
        break;
      }

      TailAcc       += GroupBytes[Cand];
      FirstKeptGroup = Cand;
    }

    if (FirstKeptGroup == 0) {
      FirstKeptGroup = 1;
    }
  }

  SplitIdx = GroupStart[FirstKeptGroup];
  FreePool (GroupStart);
  FreePool (GroupEnd);
  FreePool (GroupBytes);

  if (SplitIdx <= ActiveStart) {
    return FALSE;
  }

  if (EFI_ERROR (AgentStrBufInit (&Transcript, 4096))) {
    return FALSE;
  }

  for (Idx = ActiveStart; (Idx < SplitIdx) && (Transcript.Length < 24576U); Idx++) {
    CONST LLM_MESSAGE  *M = &Ctx->History[Idx];
    CONST CHAR8        *RoleLabel = "MSG";
    UINTN              CapLen;

    if (M->Role == LLM_ROLE_USER) {
      RoleLabel = "USER";
    } else if (M->Role == LLM_ROLE_ASSISTANT) {
      RoleLabel = "ASSISTANT";
    } else if (M->Role == LLM_ROLE_TOOL) {
      RoleLabel = (M->ToolName != NULL) ? M->ToolName : "TOOL";
    }

    CapLen = (M->Role == LLM_ROLE_TOOL) ? 1024U : 2048U;
    AgentStrBufAppendFmt (&Transcript, "[%a]\n", RoleLabel);
    if (M->ToolCallCount > 0) {
      UINTN  T;
      AgentStrBufAppend (&Transcript, "Tools called:");
      for (T = 0; T < M->ToolCallCount; T++) {
        AgentStrBufAppendFmt (&Transcript, " %a", (M->ToolCalls[T].Name != NULL) ? M->ToolCalls[T].Name : "?");
      }

      AgentStrBufAppendChar (&Transcript, '\n');
    }

    if ((M->Content != NULL) && (M->Content[0] != '\0')) {
      UINTN  Len = AsciiStrLen (M->Content);
      if (Len > CapLen) {
        UINTN  SafeLen = AgentUtf8SafeTruncLen (M->Content, CapLen);
        AgentStrBufAppendLen (&Transcript, M->Content, SafeLen);
        AgentStrBufAppend (&Transcript, "\n...(truncated)\n");
      } else {
        AgentStrBufAppend (&Transcript, M->Content);
        AgentStrBufAppendChar (&Transcript, '\n');
      }
    }
  }

  CanCallLlm = UseLlm &&
               ((Ctx->Config.ApiKey[0] != '\0') ||
                (AgentAsciiStriStr (Ctx->Config.ApiUrl, "10.0.2.2") != NULL) ||
                (AgentAsciiStriStr (Ctx->Config.ApiUrl, "127.0.0.1") != NULL) ||
                (AgentAsciiStriStr (Ctx->Config.HttpProxy, "10.0.2.2") != NULL) ||
                (AgentAsciiStriStr (Ctx->Config.HttpProxy, "127.0.0.1") != NULL));

  if (CanCallLlm && !EFI_ERROR (AgentStrBufInit (&PromptBuf, 4096))) {
    LLM_MESSAGE      TempHist[2];
    LLM_CHAT_RESULT  CompactRes;
    EFI_STATUS       ChatSt;

    ZeroMem (TempHist, sizeof (TempHist));
    TempHist[0].Role    = LLM_ROLE_SYSTEM;
    TempHist[0].Content =
      "You are a concise technical context compactor for a UEFI pre-OS AI agent. "
      "Summarize the conversation transcript below, preserving exact hardware findings, "
      "addresses, MSRs, PCI BDFs, NVRAM GUIDs/names, file paths, user goals, and open tasks. "
      "Keep the entire summary under 1500 characters using dense bullet points only.";

    if ((FocusHint != NULL) && (*FocusHint != '\0')) {
      AgentStrBufAppendFmt (&PromptBuf, "Compaction focus: %a\n\nTranscript:\n", FocusHint);
    } else {
      AgentStrBufAppend (&PromptBuf, "Summarize this prior UEFI diagnostic transcript:\n\n");
    }

    AgentStrBufAppend (&PromptBuf, (Transcript.Data != NULL) ? Transcript.Data : "");
    TempHist[1].Role    = LLM_ROLE_USER;
    TempHist[1].Content = (PromptBuf.Data != NULL) ? PromptBuf.Data : "";

    AgentUiSetStatus ("Compacting context...", TRUE);
    AgentUiRender ();

    ZeroMem (&CompactRes, sizeof (CompactRes));
    AgentUiSetBusyPump (TRUE);
    ChatSt = AgentLlmChatEx (
               &Ctx->Config,
               TempHist,
               2,
               OnHttpStageUpdate,
               AgentUiPollCancel,
               NULL,
               FALSE,
               &CompactRes
               );
    AgentUiSetBusyPump (FALSE);

    if (CompactRes.TotalTokens > 0) {
      Ctx->SessionTotalTokens += (UINT64)CompactRes.TotalTokens;
    }

    if (!EFI_ERROR (ChatSt) && CompactRes.Success &&
        (CompactRes.AssistantText != NULL) && (CompactRes.AssistantText[0] != '\0'))
    {
      UINTN  SumLen = AsciiStrLen (CompactRes.AssistantText);
      if (SumLen > 3072U) {
        UINTN  SafeLen = AgentUtf8SafeTruncLen (CompactRes.AssistantText, 3072U);
        SummaryBody = AllocateZeroPool (SafeLen + 1);
        if (SummaryBody != NULL) {
          CopyMem (SummaryBody, CompactRes.AssistantText, SafeLen);
          SummaryBody[SafeLen] = '\0';
        }
      } else {
        SummaryBody = AgentAsciiStrDup (CompactRes.AssistantText);
      }

      ModeStr = "LLM";
    }

    AgentLlmFreeResult (&CompactRes);
    AgentStrBufFree (&PromptBuf);
  }

  if (SummaryBody == NULL) {
    if (!EFI_ERROR (AgentStrBufInit (&LocalSum, 1024))) {
      AgentStrBufAppend (&LocalSum, "Local extractive summary of earlier steps:\n");
      for (Idx = ActiveStart; (Idx < SplitIdx) && (LocalSum.Length < 2048U); Idx++) {
        CONST LLM_MESSAGE  *M = &Ctx->History[Idx];
        if ((M->Content == NULL) || (M->Content[0] == '\0')) {
          continue;
        }

        if (M->Role == LLM_ROLE_USER) {
          UINTN  Len = AgentUtf8SafeTruncLen (M->Content, 240U);
          AgentStrBufAppend (&LocalSum, "- User: ");
          AgentStrBufAppendLen (&LocalSum, M->Content, Len);
          AgentStrBufAppendChar (&LocalSum, '\n');
        } else if (M->Role == LLM_ROLE_ASSISTANT) {
          UINTN  Len = AgentUtf8SafeTruncLen (M->Content, 320U);
          AgentStrBufAppend (&LocalSum, "- Assistant: ");
          AgentStrBufAppendLen (&LocalSum, M->Content, Len);
          AgentStrBufAppendChar (&LocalSum, '\n');
        } else if (M->Role == LLM_ROLE_TOOL) {
          UINTN  Len = AgentUtf8SafeTruncLen (M->Content, 180U);
          AgentStrBufAppendFmt (&LocalSum, "- Tool(%a): ", (M->ToolName != NULL) ? M->ToolName : "tool");
          AgentStrBufAppendLen (&LocalSum, M->Content, Len);
          AgentStrBufAppendChar (&LocalSum, '\n');
        }
      }

      SummaryBody = AgentAsciiStrDup ((LocalSum.Data != NULL) ? LocalSum.Data : "(compacted)");
      AgentStrBufFree (&LocalSum);
    }
  }

  AgentStrBufFree (&Transcript);
  if (SummaryBody == NULL) {
    return FALSE;
  }

  if (EFI_ERROR (AgentStrBufInit (&PromptBuf, AsciiStrLen (SummaryBody) + 96U))) {
    FreePool (SummaryBody);
    return FALSE;
  }

  AgentStrBufAppendFmt (
    &PromptBuf,
    "%a\n%a\n%a",
    AGENT_COMPACT_HEADER,
    SummaryBody,
    AGENT_COMPACT_FOOTER
    );
  FreePool (SummaryBody);

  // Non-destructive compaction: keep earlier messages in Ctx->History for UI display &
  // session reload, and insert the compaction summary right at SplitIdx.
  // Evict oldest archived messages only if the history array is nearly full.
  while ((Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES - 2U) && (SplitIdx > 1U)) {
    UINTN  PrevCount = Ctx->HistoryCount;
    EvictOldestAtomicGroup (Ctx);
    if (Ctx->HistoryCount >= PrevCount) {
      break;
    }

    if (SplitIdx > (PrevCount - Ctx->HistoryCount)) {
      SplitIdx -= (PrevCount - Ctx->HistoryCount);
    } else {
      SplitIdx = 1U;
    }
  }

  if (Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES) {
    AgentStrBufFree (&PromptBuf);
    return FALSE;
  }

  ZeroMem (&NewMsg, sizeof (NewMsg));
  NewMsg.Role    = LLM_ROLE_USER;
  NewMsg.Content = AgentAsciiStrDup ((PromptBuf.Data != NULL) ? PromptBuf.Data : AGENT_COMPACT_HEADER);
  AgentStrBufFree (&PromptBuf);
  if (NewMsg.Content == NULL) {
    return FALSE;
  }

  for (Idx = Ctx->HistoryCount; Idx > SplitIdx; Idx--) {
    Ctx->History[Idx] = Ctx->History[Idx - 1];
  }

  Ctx->History[SplitIdx] = NewMsg;
  Ctx->HistoryCount++;
  Ctx->CompactCount++;

  AfterBytes       = ComputeHistoryTotalBytes (Ctx);
  AfterActiveCount = Ctx->HistoryCount - SplitIdx;
  if ((OutReport != NULL) && (OutReportSize > 0)) {
    AsciiSPrint (
      OutReport,
      OutReportSize,
      "Context compacted (%a): %u B -> %u B (%u -> %u active msgs, full log kept)",
      ModeStr,
      (UINT32)BeforeBytes,
      (UINT32)AfterBytes,
      (UINT32)BeforeActiveCount,
      (UINT32)AfterActiveCount
      );
  }

  return TRUE;
}

STATIC
VOID
AppendHistoryMessage (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     LLM_ROLE        Role,
  IN     CONST CHAR8     *Content,
  IN     CONST CHAR8     *ToolCallId OPTIONAL,
  IN     CONST CHAR8     *ToolName   OPTIONAL,
  IN     LLM_TOOL_CALL   *ToolCalls  OPTIONAL,
  IN     UINTN           ToolCallCount
  )
{
  UINTN        Idx;
  LLM_MESSAGE  *Dst;

  while ((Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES) && (Ctx->HistoryCount > 1)) {
    UINTN  PrevCount = Ctx->HistoryCount;
    EvictOldestAtomicGroup (Ctx);
    if (Ctx->HistoryCount >= PrevCount) {
      break;
    }
  }

  Dst = &Ctx->History[Ctx->HistoryCount++];
  ZeroMem (Dst, sizeof (LLM_MESSAGE));
  Dst->Role = Role;
  if (Content != NULL) {
    if (Role == LLM_ROLE_TOOL) {
      UINTN  ContentLen = AsciiStrLen (Content);
      if (ContentLen > AGENT_MAX_TOOL_HISTORY_BYTES) {
        CONST CHAR8  *Suffix    = "\n...(truncated)";
        UINTN        SuffixLen = AsciiStrLen (Suffix);
        UINTN        SafeLen   = AgentUtf8SafeTruncLen (Content, AGENT_MAX_TOOL_HISTORY_BYTES);
        CHAR8        *Trunc     = AllocateZeroPool (SafeLen + SuffixLen + 1);
        if (Trunc != NULL) {
          CopyMem (Trunc, Content, SafeLen);
          CopyMem (Trunc + SafeLen, Suffix, SuffixLen + 1);
          Dst->Content = Trunc;
        }
      }
    }

    if (Dst->Content == NULL) {
      Dst->Content = AgentAsciiStrDup (Content);
    }
  }

  if (ToolCallId != NULL) {
    Dst->ToolCallId = AgentAsciiStrDup (ToolCallId);
  }

  if (ToolName != NULL) {
    Dst->ToolName = AgentAsciiStrDup (ToolName);
  }

  if ((ToolCalls != NULL) && (ToolCallCount > 0)) {
    Dst->ToolCalls = AllocateZeroPool (ToolCallCount * sizeof (LLM_TOOL_CALL));
    if (Dst->ToolCalls != NULL) {
      for (Idx = 0; Idx < ToolCallCount; Idx++) {
        Dst->ToolCalls[Idx].Id            = AgentAsciiStrDup (ToolCalls[Idx].Id);
        Dst->ToolCalls[Idx].Name          = AgentAsciiStrDup (ToolCalls[Idx].Name);
        Dst->ToolCalls[Idx].ArgumentsJson = AgentAsciiStrDup (ToolCalls[Idx].ArgumentsJson);
      }

      Dst->ToolCallCount = ToolCallCount;
    }
  }
}

STATIC
VOID
EFIAPI
OnHttpStageUpdate (
  IN CONST CHAR8  *StageText,
  IN VOID         *Context
  )
{
  (VOID)Context;
  if (StageText != NULL) {
    AgentUiSetStatus (StageText, TRUE);
    AgentUiRender ();
  }
}

STATIC
VOID
AppendToolResultToUi (
  IN CONST CHAR8  *Title,
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *RawJson
  )
{
  AGENT_STRBUF  Pretty;

  if (AgentUiGetRawMode ()) {
    AgentUiAppendMessage (MSG_TOOL_RESULT, Title, RawJson);
    return;
  }

  if (!EFI_ERROR (AgentStrBufInit (&Pretty, 512))) {
    AgentFormatToolResultPretty (ToolName, RawJson, &Pretty);
    AgentUiAppendMessage (
      MSG_TOOL_RESULT,
      Title,
      (Pretty.Data != NULL) ? Pretty.Data : RawJson
      );
    AgentStrBufFree (&Pretty);
  } else {
    AgentUiAppendMessage (MSG_TOOL_RESULT, Title, RawJson);
  }
}

STATIC
CONST CHAR8 *
SafetyLabelStr (
  IN AGENT_TOOL_SAFETY  Safety
  )
{
  switch (Safety) {
    case TOOL_SAFE_READONLY: return "READ-ONLY";
    case TOOL_MUTATING:      return "MUTATING (FILE WRITE)";
    case TOOL_HIGH_RISK:     return "HIGH RISK (NVRAM/POWER)";
    default:                 return "UNKNOWN";
  }
}

STATIC
BOOLEAN
EnsureApiKeyReady (
  IN AGENT_CORE_CTX  *Ctx
  );

STATIC
VOID
RunAgentReActLoop (
  IN OUT AGENT_CORE_CTX  *Ctx
  );

STATIC
VOID
HandleSlashCommand (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     CONST CHAR8     *CmdLine
  )
{
  AGENT_STRBUF          Out;
  UINTN                 Idx;
  CONST AGENT_TOOL_DEF  *Def;

  if ((AgentAsciiStriCmp (CmdLine, "/quit") == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/exit") == 0))
  {
    Ctx->QuitRequested = TRUE;
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/clear") == 0) {
    (VOID)AgentSessionDeleteSlot (Ctx->ActiveSessionSlot);
    ResetCurrentSessionInMemory (Ctx);
    SyncSessionsToUi (Ctx);
    AgentUiAppendMessage (MSG_SYSTEM, "SYSTEM", "Current session cleared (memory & saved slot).");
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/help") == 0) {
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "COMMANDS",
      "/help               Show this help\n"
      "/status             Show context budget, model, NVRAM & agent state\n"
      "/resume [1-12|last|list|delete] Popup picker (no arg) or direct session action\n"
      "/sessions           List all saved NVRAM sessions\n"
      "/save [title]       Save current session into UEFI NVRAM\n"
      "/new                Save current slot & start a clean session\n"
      "/compact [focus]    Compress earlier history into compact context\n"
      "/context [kb|auto on|off]  Inspect or adjust context budget (8..1024 KB)\n"
      "/retry              Re-run the last user prompt from clean turn state\n"
      "/continue           Resume interrupted turn keeping completed tool results\n"
      "/undo               Remove the last user turn & its tool outputs\n"
      "/steps [1..64]      Show or set max ReAct steps per turn\n"
      "/ro                 Toggle Read-Only hardware protection mode\n"
      "/prompt [text|reset]  Inspect, override, or reset system prompt\n"
      "/policy [show|allow|ask|deny|reset]  Per-tool policy (supports lua_ro)\n"
      "/audit [N]          Show recent mutation audit log (\\EFI\\AiAgent\\audit.log)\n"
      "/rollback [id|last] Revert a recorded MEM/MSR/PCI/NVRAM/FS write\n"
      "/plan [show|add|done|clear]  Manage task checklist\n"
      "/memory [show|add|clear]     Persistent hardware notes (memory.md)\n"
      "/rules [show|reload]         Local rules & skills playbooks\n"
      "/stream [on|off]    Toggle SSE streaming responses\n"
      "/find [keyword]     Search & highlight chat messages\n"
      "/testapi            Test API endpoint connectivity & latency\n"
      "/tools              List all UEFI/hardware/HII/Lua tools\n"
      "/models / /model    List or switch active AI model\n"
      "/reasoning [lvl]    Set reasoning effort (off|low|medium|high)\n"
      "/config             Show active config, context & TLS settings\n"
      "/net / /reconnect   Inspect/connect UEFI & USB RNDIS networking\n"
      "/netdebug           Show USB/UEFI network diagnostic log\n"
      "/display [subcmd]   Inspect/tune GOP mode, aspect & scaling\n"
      "/run <tool> [json]  Execute a UEFI tool locally\n"
      "/lua <code>         Execute an embedded Lua 5.4 script\n"
      "/luafile <path> [args...]  Execute a Lua script file from ESP\n"
      "/cc <src.c> [out.efi]      Compile C to PE32+ .efi with TinyCC\n"
      "/crun <src.c|code>         Compile & run C in memory (ConOut capture)\n"
      "/efirun <path.efi> [args]  Run .efi image via LoadImage/StartImage\n"
      "/raw / /theme / /auto  Toggle JSON view, Dark theme, or Auto-run\n"
      "/lang [zh-CN|en-US|auto|list]  Switch UI language via EDK II HII (.uni)\n"
      "/export [path]      Export chat log to ESP Markdown\n"
      "/clear              Clear screen & in-memory history\n"
      "/quit               Save session & exit cleanly"
      );
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/status") == 0) {
    UINTN   UsedBytes   = ComputeHistoryTotalBytes (Ctx);
    UINTN   MaxBytes    = GetContextMaxBytes (Ctx);
    UINTN   Pct         = (MaxBytes > 0) ? ((UsedBytes * 100U) / MaxBytes) : 0U;
    UINTN   ActiveStart = GetActiveHistoryStartIdx (Ctx);
    UINTN   ActiveMsgs  = (Ctx->HistoryCount > ActiveStart) ? (Ctx->HistoryCount - ActiveStart) : 0U;
    UINT64  FreeNv      = 0;
    UINT64  MaxVar      = 0;
    CHAR8   Msg[384];

    AgentSessionQueryNvramSpace (&FreeNv, &MaxVar);
    AsciiSPrint (
      Msg,
      sizeof (Msg),
      "Model      : %a (Reasoning: %a)\n"
      "Context    : %u / %u KB (%u%%) | Active: %u / Total: %u | Compacts: %u | AutoCompact: %a\n"
      "Tokens     : %lu | MaxSteps: %u | ReadOnly: %a | AutoApprove: %a\n"
      "Session    : #%u (ESP slot%u.uas) | Free NVRAM: %lu KB | MaxVar: %lu KB",
      Ctx->Config.Model,
      AgentReasoningEffortLabel (Ctx->Config.ReasoningEffort),
      (UINT32)((UsedBytes + 1023U) / 1024U),
      Ctx->Config.ContextMaxKb,
      (UINT32)Pct,
      (UINT32)ActiveMsgs,
      (UINT32)((Ctx->HistoryCount > 0) ? (Ctx->HistoryCount - 1U) : 0U),
      Ctx->CompactCount,
      Ctx->Config.AutoCompact ? "ON" : "OFF",
      Ctx->SessionTotalTokens,
      Ctx->Config.MaxSteps,
      Ctx->Config.ReadOnlyMode ? "ON" : "OFF",
      AgentUiGetAutoApprove () ? "ON" : "OFF",
      (UINT32)(Ctx->ActiveSessionSlot + 1U),
      (UINT32)(Ctx->ActiveSessionSlot + 1U),
      FreeNv / 1024ULL,
      MaxVar / 1024ULL
      );
    AgentUiAppendMessage (MSG_SYSTEM, "STATUS", Msg);
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/sessions") == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/resume list") == 0))
  {
    if (!EFI_ERROR (AgentStrBufInit (&Out, 1024))) {
      UINTN   S;
      UINT64  FreeNv = 0;
      UINT64  MaxVar = 0;

      AgentSessionQueryNvramSpace (&FreeNv, &MaxVar);
      AgentStrBufAppendFmt (
        &Out,
        "Saved Sessions in UEFI NVRAM (Active Slot #%u, Free NVRAM %lu KB):\n",
        (UINT32)(Ctx->ActiveSessionSlot + 1U),
        FreeNv / 1024ULL
        );
      for (S = 0; S < AGENT_SESSION_MAX_SLOTS; S++) {
        AGENT_SESSION_SLOT_INFO  Info;
        if (!EFI_ERROR (AgentSessionGetSlotInfo (S, &Info)) && Info.Exists) {
          AgentStrBufAppendFmt (
            &Out,
            "  [%u] %04u-%02u-%02u %02u:%02u | %u msgs | %u B | %a | \"%a\"\n",
            (UINT32)(S + 1U),
            (UINT32)Info.Timestamp.Year,
            (UINT32)Info.Timestamp.Month,
            (UINT32)Info.Timestamp.Day,
            (UINT32)Info.Timestamp.Hour,
            (UINT32)Info.Timestamp.Minute,
            (UINT32)Info.MsgCount,
            Info.ByteSize,
            (Info.Model[0] != '\0') ? Info.Model : "?",
            (Info.Title[0] != '\0') ? Info.Title : "(session)"
            );
        } else {
          AgentStrBufAppendFmt (&Out, "  [%u] <empty>\n", (UINT32)(S + 1U));
        }
      }

      AgentStrBufAppend (&Out, "Use '/resume' (popup picker), '/resume <1-12|last>', or '/resume delete <1-12|all>'.");
      AgentUiAppendMessage (MSG_SYSTEM, "SESSIONS", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/resume") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/resume ", 8) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/resume ", 8) == 0) ? (CmdLine + 8) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if (AgentAsciiStrniCmp (Arg, "delete", 6) == 0) {
      CONST CHAR8  *DelArg = Arg + 6;
      while (*DelArg == ' ') {
        DelArg++;
      }

      if ((AgentAsciiStriCmp (DelArg, "all") == 0) || (*DelArg == '\0')) {
        AgentSessionDeleteAll ();
        ResetCurrentSessionInMemory (Ctx);
        Ctx->ActiveSessionSlot = 0;
        SyncSessionsToUi (Ctx);
        AgentUiAppendMessage (MSG_SYSTEM, "RESUME", "Deleted all saved sessions and cleared active chat.");
      } else {
        UINTN  Slot = 0;
        if (ParseSessionSlotArg (DelArg, &Slot)) {
          EFI_STATUS  DelSt = AgentSessionDeleteSlot (Slot);
          CHAR8       Msg[128];
          if (Slot == Ctx->ActiveSessionSlot) {
            ResetCurrentSessionInMemory (Ctx);
          }

          SyncSessionsToUi (Ctx);
          AsciiSPrint (Msg, sizeof (Msg), "Delete slot #%u -> %r", (UINT32)(Slot + 1U), DelSt);
          AgentUiAppendMessage (EFI_ERROR (DelSt) ? MSG_ERROR : MSG_SYSTEM, "RESUME", Msg);
        } else {
          AgentUiAppendMessage (MSG_ERROR, "RESUME", "Usage: /resume delete <1-12|all>");
        }
      }

      return;
    }

    {
      UINTN                    TargetSlot = 0;
      AGENT_SESSION_SLOT_INFO  Info;
      LLM_MESSAGE              *LoadedMsgs;
      UINTN                    LoadedCnt = 0;
      EFI_STATUS               LoadSt;

      if (*Arg == '\0') {
        BOOLEAN  DeletedAny = FALSE;

        while (TRUE) {
          AGENT_SESSION_SLOT_INFO  Slots[AGENT_SESSION_MAX_SLOTS];
          UINTN                    SlotCount  = 0;
          UINTN                    LatestSlot = 0;
          UINTN                    DefaultIdx = 0;
          UINTN                    S;
          AGENT_UI_SESSION_ACTION  Action;

          for (S = 0; S < AGENT_SESSION_MAX_SLOTS; S++) {
            AGENT_SESSION_SLOT_INFO  Cur;
            if (!EFI_ERROR (AgentSessionGetSlotInfo (S, &Cur)) && Cur.Exists) {
              Slots[SlotCount++] = Cur;
            }
          }

          if (SlotCount == 0) {
            AgentUiAppendMessage (
              DeletedAny ? MSG_SYSTEM : MSG_ERROR,
              "RESUME",
              DeletedAny ? "Deleted session from NVRAM. No saved sessions remain." : "No saved session found in NVRAM."
              );
            return;
          }

          SortSessionsNewestFirst (Slots, SlotCount, Ctx->ActiveSessionSlot);
          if (AgentSessionFindLatestSlot (&LatestSlot, NULL)) {
            for (S = 0; S < SlotCount; S++) {
              if (Slots[S].Slot == LatestSlot) {
                DefaultIdx = S;
                break;
              }
            }
          }

          Action = AgentUiSelectSession (Slots, SlotCount, Ctx->ActiveSessionSlot, DefaultIdx, &TargetSlot);
          if (Action == UI_SESSION_CANCEL) {
            return;
          }

          if (Action == UI_SESSION_DELETE_ALL) {
            AgentSessionDeleteAll ();
            ResetCurrentSessionInMemory (Ctx);
            Ctx->ActiveSessionSlot = 0;
            SyncSessionsToUi (Ctx);
            AgentUiAppendMessage (MSG_SYSTEM, "RESUME", "Deleted all saved sessions and cleared active chat.");
            return;
          }

          if (Action == UI_SESSION_DELETE) {
            (VOID)AgentSessionDeleteSlot (TargetSlot);
            if (TargetSlot == Ctx->ActiveSessionSlot) {
              ResetCurrentSessionInMemory (Ctx);
            }

            SyncSessionsToUi (Ctx);
            DeletedAny = TRUE;
            continue;
          }

          break;
        }
      } else if (AgentAsciiStriCmp (Arg, "last") == 0) {
        if (!AgentSessionFindLatestSlot (&TargetSlot, &Info)) {
          AgentUiAppendMessage (MSG_ERROR, "RESUME", "No saved session found.");
          return;
        }
      } else if (!ParseSessionSlotArg (Arg, &TargetSlot)) {
        AgentUiAppendMessage (MSG_ERROR, "RESUME", "Usage: /resume [1-12|last|list|delete <1-12|all>]");
        return;
      }

      LoadedMsgs = AllocateZeroPool (AGENT_MAX_HISTORY_MESSAGES * sizeof (LLM_MESSAGE));
      if (LoadedMsgs == NULL) {
        AgentUiAppendMessage (MSG_ERROR, "RESUME", "Out of memory restoring session.");
        return;
      }

      LoadSt = AgentSessionLoadSlot (
                 TargetSlot,
                 LoadedMsgs,
                 AGENT_MAX_HISTORY_MESSAGES - 1,
                 &LoadedCnt,
                 &Info
                 );
      if (EFI_ERROR (LoadSt) || (LoadedCnt == 0)) {
        FreePool (LoadedMsgs);
        AgentUiAppendMessage (MSG_ERROR, "RESUME", "Saved session slot is empty or unreadable.");
        return;
      }

      for (Idx = 1; Idx < Ctx->HistoryCount; Idx++) {
        AgentLlmFreeMessage (&Ctx->History[Idx]);
      }

      Ctx->HistoryCount = 1;
      for (Idx = 0; Idx < LoadedCnt; Idx++) {
        Ctx->History[Ctx->HistoryCount++] = LoadedMsgs[Idx];
      }

      FreePool (LoadedMsgs);
      SanitizeHistoryBeforeRequest (Ctx);
      Ctx->ActiveSessionSlot    = TargetSlot;
      Ctx->SessionExportPath[0] = '\0';
      Ctx->SessionTotalTokens   = Info.TotalTokens;
      CopyAsciiSafeCore (Ctx->CustomSessionTitle, sizeof (Ctx->CustomSessionTitle), Info.Title);
      if (Info.Model[0] != '\0') {
        if (AgentConfigSelectModelByName (&Ctx->Config, Info.Model)) {
          AgentUiUpdateConfig (&Ctx->Config);
        }
      }

      Ctx->LastUserPrompt[0] = '\0';
      for (Idx = Ctx->HistoryCount; Idx > 1; Idx--) {
        CONST LLM_MESSAGE  *M = &Ctx->History[Idx - 1];
        if ((M->Role == LLM_ROLE_USER) && !IsCompactedContextMsg (M) && (M->Content != NULL)) {
          CopyAsciiSafeCore (Ctx->LastUserPrompt, sizeof (Ctx->LastUserPrompt), M->Content);
          break;
        }
      }

      ReplayHistoryToUi (Ctx);
      SyncSessionsToUi (Ctx);
      {
        CHAR8  Banner[192];
        AsciiSPrint (
          Banner,
          sizeof (Banner),
          "Restored session slot #%u (%u msgs, %u B, \"%a\").",
          (UINT32)(TargetSlot + 1U),
          (UINT32)Ctx->HistoryCount - 1U,
          Info.ByteSize,
          (Info.Title[0] != '\0') ? Info.Title : "(session)"
          );
        AgentUiAppendMessage (MSG_SYSTEM, "RESUME", Banner);
      }
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/save") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/save ", 6) == 0))
  {
    CONST CHAR8  *TitleArg = (AgentAsciiStrniCmp (CmdLine, "/save ", 6) == 0) ? (CmdLine + 6) : "";
    UINTN        BytesWritten = 0;
    CHAR8        VarName[24];
    EFI_STATUS   SaveSt;
    UINT64       FreeNv = 0;
    UINT64       MaxVar = 0;
    CHAR8        Msg[192];

    while (*TitleArg == ' ') {
      TitleArg++;
    }

    if (*TitleArg != '\0') {
      CopyAsciiSafeCore (Ctx->CustomSessionTitle, sizeof (Ctx->CustomSessionTitle), TitleArg);
    }

    if (Ctx->HistoryCount <= 1) {
      AgentUiAppendMessage (MSG_ERROR, "SAVE", "Nothing to save yet (conversation history is empty).");
      return;
    }

    SaveSt = AgentSessionSaveSlot (
               Ctx->ActiveSessionSlot,
               Ctx->Config.Model,
               (Ctx->CustomSessionTitle[0] != '\0') ? Ctx->CustomSessionTitle : NULL,
               (UINT32)((Ctx->SessionTotalTokens > MAX_UINT32) ? MAX_UINT32 : Ctx->SessionTotalTokens),
               Ctx->History,
               Ctx->HistoryCount,
               &BytesWritten,
               VarName,
               sizeof (VarName)
               );
    AgentSessionQueryNvramSpace (&FreeNv, &MaxVar);
    if (EFI_ERROR (SaveSt)) {
      AsciiSPrint (Msg, sizeof (Msg), "NVRAM save failed (%r, Free=%lu KB)", SaveSt, FreeNv / 1024ULL);
      AgentUiAppendMessage (MSG_ERROR, "SAVE", Msg);
    } else {
      AsciiSPrint (
        Msg,
        sizeof (Msg),
        "Saved slot #%u (%a): %u B written, %lu KB NVRAM free.",
        (UINT32)(Ctx->ActiveSessionSlot + 1U),
        VarName,
        (UINT32)BytesWritten,
        FreeNv / 1024ULL
        );
      SyncSessionsToUi (Ctx);
      AgentUiAppendMessage (MSG_SYSTEM, "SAVE", Msg);
    }

    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/new") == 0) {
    CHAR8  Msg[160];

    AutoSaveSessionIfNeeded (Ctx);
    Ctx->ActiveSessionSlot = AgentSessionPickNextSlot ();
    ResetCurrentSessionInMemory (Ctx);
    SyncSessionsToUi (Ctx);
    AsciiSPrint (
      Msg,
      sizeof (Msg),
      "Started new session (slot #%u). Previous session kept in history.",
      (UINT32)(Ctx->ActiveSessionSlot + 1U)
      );
    AgentUiAppendMessage (MSG_SYSTEM, "NEW SESSION", Msg);
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/compact") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/compact ", 9) == 0))
  {
    CONST CHAR8  *Focus = (AgentAsciiStrniCmp (CmdLine, "/compact ", 9) == 0) ? (CmdLine + 9) : NULL;
    CHAR8        Report[192];

    if (Focus != NULL) {
      while (*Focus == ' ') {
        Focus++;
      }

      if (*Focus == '\0') {
        Focus = NULL;
      }
    }

    Report[0] = '\0';
    if (CompactConversationHistory (Ctx, Focus, TRUE, TRUE, Report, sizeof (Report))) {
      AgentUiAppendMessage (MSG_SYSTEM, "COMPACT", Report);
      AutoSaveSessionIfNeeded (Ctx);
    } else {
      AgentUiAppendMessage (MSG_SYSTEM, "COMPACT", "Not enough conversation history to compact.");
    }

    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/context") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/context ", 9) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/context ", 9) == 0) ? (CmdLine + 9) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if (*Arg == '\0') {
      UINTN  UsedBytes   = ComputeHistoryTotalBytes (Ctx);
      UINTN  MaxBytes    = GetContextMaxBytes (Ctx);
      UINTN  Pct         = (MaxBytes > 0) ? ((UsedBytes * 100U) / MaxBytes) : 0U;
      UINTN  ActiveStart = GetActiveHistoryStartIdx (Ctx);
      UINTN  ActiveMsgs  = (Ctx->HistoryCount > ActiveStart) ? (Ctx->HistoryCount - ActiveStart) : 0U;
      CHAR8  Msg[192];
      AsciiSPrint (
        Msg,
        sizeof (Msg),
        "Context usage: %u / %u KB (%u%%), active %u / total %u msgs, Compacts: %u, AutoCompact: %a\n"
        "Set via '/context <8..1024>' or '/context auto <on|off>'.",
        (UINT32)((UsedBytes + 1023U) / 1024U),
        Ctx->Config.ContextMaxKb,
        (UINT32)Pct,
        (UINT32)ActiveMsgs,
        (UINT32)((Ctx->HistoryCount > 0) ? (Ctx->HistoryCount - 1U) : 0U),
        Ctx->CompactCount,
        Ctx->Config.AutoCompact ? "ON" : "OFF"
        );
      AgentUiAppendMessage (MSG_SYSTEM, "CONTEXT", Msg);
    } else if (AgentAsciiStrniCmp (Arg, "auto", 4) == 0) {
      CONST CHAR8  *Sub = Arg + 4;
      while (*Sub == ' ') {
        Sub++;
      }

      if ((AgentAsciiStriCmp (Sub, "on") == 0) || (AgentAsciiStriCmp (Sub, "1") == 0) || (AgentAsciiStriCmp (Sub, "true") == 0)) {
        Ctx->Config.AutoCompact = TRUE;
      } else if ((AgentAsciiStriCmp (Sub, "off") == 0) || (AgentAsciiStriCmp (Sub, "0") == 0) || (AgentAsciiStriCmp (Sub, "false") == 0)) {
        Ctx->Config.AutoCompact = FALSE;
      } else {
        Ctx->Config.AutoCompact = !Ctx->Config.AutoCompact;
      }

      AgentUiUpdateConfig (&Ctx->Config);
      AgentUiAppendMessage (MSG_SYSTEM, "CONTEXT", Ctx->Config.AutoCompact ? "Auto-compact: ON" : "Auto-compact: OFF");
    } else {
      UINT64  Val = 0;
      if (AgentParseUint64 (Arg, &Val) && (Val >= 8ULL) && (Val <= 1024ULL)) {
        CHAR8  Msg[96];
        Ctx->Config.ContextMaxKb = (UINT32)Val;
        AgentUiUpdateConfig (&Ctx->Config);
        AsciiSPrint (Msg, sizeof (Msg), "Context budget updated -> %u KB", Ctx->Config.ContextMaxKb);
        AgentUiAppendMessage (MSG_SYSTEM, "CONTEXT", Msg);
      } else {
        AgentUiAppendMessage (MSG_ERROR, "CONTEXT", "Usage: /context [<8..1024>|auto <on|off>]");
      }
    }

    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/retry") == 0) {
    CHAR8  RetryPrompt[512];
    UINTN  LastUserIdx = 0;

    if (Ctx->LastUserPrompt[0] == '\0') {
      AgentUiAppendMessage (MSG_ERROR, "RETRY", "No previous prompt to retry.");
      return;
    }

    CopyAsciiSafeCore (RetryPrompt, sizeof (RetryPrompt), Ctx->LastUserPrompt);
    for (Idx = Ctx->HistoryCount; Idx > 1; Idx--) {
      CONST LLM_MESSAGE  *M = &Ctx->History[Idx - 1];
      if ((M->Role == LLM_ROLE_USER) && !IsCompactedContextMsg (M)) {
        LastUserIdx = Idx - 1;
        break;
      }
    }

    if (LastUserIdx >= 1) {
      DropHistoryRange (Ctx, LastUserIdx, Ctx->HistoryCount - LastUserIdx);
    }

    ReplayHistoryToUi (Ctx);
    AgentCoreProcessInput (Ctx, RetryPrompt);
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/continue") == 0) {
    CONST LLM_MESSAGE  *Last;

    if (Ctx->HistoryCount <= 1) {
      AgentUiAppendMessage (MSG_ERROR, "CONTINUE", "Nothing to continue.");
      return;
    }

    Last = &Ctx->History[Ctx->HistoryCount - 1];
    if ((Last->Role == LLM_ROLE_ASSISTANT) && (Last->ToolCallCount == 0)) {
      AgentUiAppendMessage (MSG_SYSTEM, "CONTINUE", "Last turn already finished; send a new prompt or use /retry.");
      return;
    }

    if (!EnsureApiKeyReady (Ctx)) {
      return;
    }

    Ctx->RecentCallCount = 0;
    Ctx->RecentCallWrite = 0;
    ZeroMem (Ctx->RecentCalls, sizeof (Ctx->RecentCalls));
    AgentUiAppendMessage (MSG_SYSTEM, "CONTINUE", "Resuming turn from saved tool results...");
    RunAgentReActLoop (Ctx);
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/undo") == 0) {
    UINTN  LastUserIdx = 0;
    CHAR8  Msg[128];

    for (Idx = Ctx->HistoryCount; Idx > 1; Idx--) {
      CONST LLM_MESSAGE  *M = &Ctx->History[Idx - 1];
      if ((M->Role == LLM_ROLE_USER) && !IsCompactedContextMsg (M)) {
        LastUserIdx = Idx - 1;
        break;
      }
    }

    if (LastUserIdx == 0) {
      AgentUiAppendMessage (MSG_ERROR, "UNDO", "Nothing to undo.");
      return;
    }

    {
      UINTN  Removed = Ctx->HistoryCount - LastUserIdx;
      DropHistoryRange (Ctx, LastUserIdx, Removed);
      ReplayHistoryToUi (Ctx);
      AsciiSPrint (Msg, sizeof (Msg), "Removed last turn (%u history messages).", (UINT32)Removed);
      AgentUiAppendMessage (MSG_SYSTEM, "UNDO", Msg);
      AutoSaveSessionIfNeeded (Ctx);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/steps") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/steps ", 7) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/steps ", 7) == 0) ? (CmdLine + 7) : "";
    CHAR8        Msg[96];

    while (*Arg == ' ') {
      Arg++;
    }

    if (*Arg == '\0') {
      AsciiSPrint (Msg, sizeof (Msg), "Max ReAct steps per turn: %u (range 1..64)", Ctx->Config.MaxSteps);
      AgentUiAppendMessage (MSG_SYSTEM, "STEPS", Msg);
    } else {
      UINT64  Val = 0;
      if (AgentParseUint64 (Arg, &Val) && (Val >= 1ULL) && (Val <= 64ULL)) {
        Ctx->Config.MaxSteps = (UINT32)Val;
        AgentUiUpdateConfig (&Ctx->Config);
        AsciiSPrint (Msg, sizeof (Msg), "Max steps updated -> %u", Ctx->Config.MaxSteps);
        AgentUiAppendMessage (MSG_SYSTEM, "STEPS", Msg);
      } else {
        AgentUiAppendMessage (MSG_ERROR, "STEPS", "Usage: /steps <1..64>");
      }
    }

    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/ro") == 0) {
    Ctx->Config.ReadOnlyMode = !Ctx->Config.ReadOnlyMode;
    AgentPolicySetReadOnlyMode (Ctx->Config.ReadOnlyMode);
    AgentUiUpdateConfig (&Ctx->Config);
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "SAFETY",
      Ctx->Config.ReadOnlyMode ? "Read-Only mode: ON (mutations blocked)" : "Read-Only mode: OFF"
      );
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/prompt") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/prompt ", 8) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/prompt ", 8) == 0) ? (CmdLine + 8) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if (*Arg == '\0') {
      AgentUiAppendMessage (MSG_SYSTEM, "SYSTEM PROMPT", Ctx->Config.SystemPrompt);
      return;
    }

    if (AgentAsciiStriCmp (Arg, "reset") == 0) {
      CopyAsciiSafeCore (Ctx->Config.SystemPrompt, sizeof (Ctx->Config.SystemPrompt), Ctx->DefaultSystemPrompt);
    } else {
      CopyAsciiSafeCore (Ctx->Config.SystemPrompt, sizeof (Ctx->Config.SystemPrompt), Arg);
    }

    if (Ctx->HistoryCount > 0) {
      if (Ctx->History[0].Content != NULL) {
        FreePool (Ctx->History[0].Content);
      }

      Ctx->History[0].Content = AgentAsciiStrDup (Ctx->Config.SystemPrompt);
    }

    AgentUiUpdateConfig (&Ctx->Config);
    RebuildEffectiveSystemPrompt (Ctx);
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "SYSTEM PROMPT",
      (AgentAsciiStriCmp (Arg, "reset") == 0) ? "System prompt reset to default." : "System prompt updated."
      );
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/policy") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/policy ", 8) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/policy ", 8) == 0) ? (CmdLine + 8) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if ((*Arg == '\0') || (AgentAsciiStriCmp (Arg, "show") == 0)) {
      if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
        AgentPolicyFormat (&Ctx->Config, &Out);
        AgentUiAppendMessage (MSG_SYSTEM, "POLICY", Out.Data);
        AgentStrBufFree (&Out);
      }
    } else if (AgentAsciiStriCmp (Arg, "reset") == 0) {
      AgentPolicyReset (&Ctx->Config);
      AgentUiAppendMessage (MSG_SYSTEM, "POLICY", "Reset per-tool policies to agent.ini defaults.");
    } else if ((AgentAsciiStrniCmp (Arg, "allow ", 6) == 0) ||
               (AgentAsciiStrniCmp (Arg, "ask ", 4) == 0) ||
               (AgentAsciiStrniCmp (Arg, "deny ", 5) == 0))
    {
      AGENT_POLICY_RULE  Rule = AGENT_POLICY_DEFAULT;
      CONST CHAR8        *Tool;
      CHAR8              Msg[128];

      if (AgentAsciiStrniCmp (Arg, "allow ", 6) == 0) {
        Rule = AGENT_POLICY_ALLOW;
        Tool = Arg + 6;
      } else if (AgentAsciiStrniCmp (Arg, "ask ", 4) == 0) {
        Rule = AGENT_POLICY_ASK;
        Tool = Arg + 4;
      } else {
        Rule = AGENT_POLICY_DENY;
        Tool = Arg + 5;
      }

      while (*Tool == ' ') {
        Tool++;
      }

      if (*Tool == '\0') {
        AgentUiAppendMessage (MSG_ERROR, "POLICY", "Usage: /policy <allow|ask|deny> <tool_name|lua_ro>");
      } else {
        AgentPolicySetRule (Tool, Rule);
        AsciiSPrint (
          Msg,
          sizeof (Msg),
          "Set policy: %a -> %a",
          Tool,
          (Rule == AGENT_POLICY_ALLOW) ? "ALLOW" : ((Rule == AGENT_POLICY_ASK) ? "ASK" : "DENY")
          );
        AgentUiAppendMessage (MSG_SYSTEM, "POLICY", Msg);
      }
    } else {
      AgentUiAppendMessage (MSG_ERROR, "POLICY", "Usage: /policy [show | allow <tool|lua_ro> | ask <tool> | deny <tool> | reset]");
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/audit") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/audit ", 7) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/audit ", 7) == 0) ? (CmdLine + 7) : "";
    UINT64       MaxN = 16;
    while (*Arg == ' ') {
      Arg++;
    }

    if (*Arg != '\0') {
      AgentParseUint64 (Arg, &MaxN);
    }

    if (!EFI_ERROR (AgentStrBufInit (&Out, 1024))) {
      AgentAuditFormatList ((UINTN)MaxN, &Out);
      AgentUiAppendMessage (MSG_SYSTEM, "AUDIT LOG", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/rollback") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/rollback ", 10) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/rollback ", 10) == 0) ? (CmdLine + 10) : "";
    UINT64       Id   = 0;
    CHAR8        ConfirmDetail[220];

    while (*Arg == ' ') {
      Arg++;
    }

    if ((*Arg != '\0') && (AgentAsciiStriCmp (Arg, "last") != 0)) {
      if (!AgentParseUint64 (Arg, &Id)) {
        AgentUiAppendMessage (MSG_ERROR, "ROLLBACK", "Usage: /rollback [id|last]");
        return;
      }
    }

    if (Id == 0) {
      UINT32  LatestId = 0;
      if (!AgentAuditGetLatestRollbackInfo (&LatestId, ConfirmDetail, sizeof (ConfirmDetail))) {
        AgentUiAppendMessage (MSG_SYSTEM, "ROLLBACK", "No revertable audit entries available.");
        return;
      }
    } else {
      AsciiSPrint (ConfirmDetail, sizeof (ConfirmDetail), "Revert audit entry #%lu", Id);
    }

    if (!AgentUiGetAutoApprove () &&
        !AgentUiConfirmAction ("rollback", "HIGH RISK (RESTORE)", ConfirmDetail))
    {
      AgentUiAppendMessage (MSG_SYSTEM, "ROLLBACK", "Rollback cancelled by user.");
      return;
    }

    if (!EFI_ERROR (AgentStrBufInit (&Out, 256))) {
      EFI_STATUS  RbSt = AgentAuditRollback ((UINT32)Id, &Out);
      AgentUiAppendMessage (EFI_ERROR (RbSt) ? MSG_ERROR : MSG_SYSTEM, "ROLLBACK", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/plan") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/plan ", 6) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/plan ", 6) == 0) ? (CmdLine + 6) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if ((*Arg == '\0') || (AgentAsciiStriCmp (Arg, "show") == 0)) {
      if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
        AgentPlanFormat (&Out);
        AgentUiAppendMessage (MSG_SYSTEM, "PLAN", Out.Data);
        AgentStrBufFree (&Out);
      }
    } else if (AgentAsciiStriCmp (Arg, "clear") == 0) {
      AgentPlanClear ();
      RebuildEffectiveSystemPrompt (Ctx);
      AgentUiAppendMessage (MSG_SYSTEM, "PLAN", "Cleared active plan.");
    } else if (AgentAsciiStrniCmp (Arg, "add ", 4) == 0) {
      AgentPlanAdd (Arg + 4, AGENT_PLAN_PENDING);
      RebuildEffectiveSystemPrompt (Ctx);
      if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
        AgentPlanFormat (&Out);
        AgentUiAppendMessage (MSG_SYSTEM, "PLAN", Out.Data);
        AgentStrBufFree (&Out);
      }
    } else if (AgentAsciiStrniCmp (Arg, "done ", 5) == 0) {
      UINT64  Idx64 = 0;
      if (AgentParseUint64 (Arg + 5, &Idx64)) {
        AgentPlanSetStatus ((UINTN)Idx64, AGENT_PLAN_DONE);
        RebuildEffectiveSystemPrompt (Ctx);
      }

      if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
        AgentPlanFormat (&Out);
        AgentUiAppendMessage (MSG_SYSTEM, "PLAN", Out.Data);
        AgentStrBufFree (&Out);
      }
    } else {
      AgentUiAppendMessage (MSG_ERROR, "PLAN", "Usage: /plan [show | add <text> | done <idx> | clear]");
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/memory") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/memory ", 8) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/memory ", 8) == 0) ? (CmdLine + 8) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if ((*Arg == '\0') || (AgentAsciiStriCmp (Arg, "show") == 0)) {
      AgentUiAppendMessage (
        MSG_SYSTEM,
        "MEMORY (\\EFI\\AiAgent\\memory.md)",
        ((Ctx->MemoryText != NULL) && (Ctx->MemoryText[0] != '\0')) ? Ctx->MemoryText : "(empty)"
        );
    } else if (AgentAsciiStriCmp (Arg, "clear") == 0) {
      (VOID)AgentWriteFileToEsp (AGENT_MEMORY_PATH, "", 0);
      LoadRulesMemoryAndSkills (Ctx);
      RebuildEffectiveSystemPrompt (Ctx);
      AgentUiAppendMessage (MSG_SYSTEM, "MEMORY", "Cleared \\EFI\\AiAgent\\memory.md");
    } else if (AgentAsciiStrniCmp (Arg, "add ", 4) == 0) {
      AGENT_STRBUF  Buf;
      if (!EFI_ERROR (AgentStrBufInit (&Buf, 256))) {
        if ((Ctx->MemoryText != NULL) && (Ctx->MemoryText[0] != '\0')) {
          AgentStrBufAppend (&Buf, Ctx->MemoryText);
          if ((Buf.Length > 0) && (Buf.Data[Buf.Length - 1] != '\n')) {
            AgentStrBufAppendChar (&Buf, '\n');
          }
        }

        AgentStrBufAppendFmt (&Buf, "- %a\n", Arg + 4);
        AgentWriteFileToEsp (AGENT_MEMORY_PATH, Buf.Data, Buf.Length);
        AgentStrBufFree (&Buf);
        LoadRulesMemoryAndSkills (Ctx);
        RebuildEffectiveSystemPrompt (Ctx);
        AgentUiAppendMessage (MSG_SYSTEM, "MEMORY", "Saved note to \\EFI\\AiAgent\\memory.md");
      }
    } else {
      AgentUiAppendMessage (MSG_ERROR, "MEMORY", "Usage: /memory [show | add <note> | clear]");
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/rules") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/rules ", 7) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/rules ", 7) == 0) ? (CmdLine + 7) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if (AgentAsciiStriCmp (Arg, "reload") == 0) {
      LoadRulesMemoryAndSkills (Ctx);
      RebuildEffectiveSystemPrompt (Ctx);
      AgentUiAppendMessage (MSG_SYSTEM, "RULES", "Reloaded rules.md, memory.md, and skills directory.");
      return;
    }

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentStrBufAppend (&Out, "Rules (\\EFI\\AiAgent\\rules.md):\n");
      AgentStrBufAppend (&Out, ((Ctx->RulesText != NULL) && (Ctx->RulesText[0] != '\0')) ? Ctx->RulesText : "(none)\n");
      AgentStrBufAppendFmt (&Out, "\nSkills (\\EFI\\AiAgent\\skills\\): %u files\n", (UINT32)Ctx->SkillCount);
      for (Idx = 0; Idx < Ctx->SkillCount; Idx++) {
        AgentStrBufAppendFmt (&Out, "  - %a\n", Ctx->SkillNames[Idx]);
      }

      AgentUiAppendMessage (MSG_SYSTEM, "RULES & SKILLS", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/stream") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/stream ", 8) == 0))
  {
    CONST CHAR8  *Arg = (AgentAsciiStrniCmp (CmdLine, "/stream ", 8) == 0) ? (CmdLine + 8) : "";
    while (*Arg == ' ') {
      Arg++;
    }

    if ((AgentAsciiStriCmp (Arg, "on") == 0) || (AgentAsciiStriCmp (Arg, "1") == 0) || (AgentAsciiStriCmp (Arg, "true") == 0)) {
      Ctx->Config.StreamEnabled = TRUE;
    } else if ((AgentAsciiStriCmp (Arg, "off") == 0) || (AgentAsciiStriCmp (Arg, "0") == 0) || (AgentAsciiStriCmp (Arg, "false") == 0)) {
      Ctx->Config.StreamEnabled = FALSE;
    } else if (*Arg == '\0') {
      Ctx->Config.StreamEnabled = !Ctx->Config.StreamEnabled;
    }

    AgentUiUpdateConfig (&Ctx->Config);
    AgentUiAppendMessage (MSG_SYSTEM, "STREAM", Ctx->Config.StreamEnabled ? "SSE Streaming: ON" : "SSE Streaming: OFF");
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/find") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/find ", 6) == 0))
  {
    CONST CHAR8  *Kw = (AgentAsciiStrniCmp (CmdLine, "/find ", 6) == 0) ? (CmdLine + 6) : "";
    while (*Kw == ' ') {
      Kw++;
    }

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentUiSearchMessages ((*Kw != '\0') ? Kw : NULL, &Out);
      AgentUiAppendMessage (MSG_SYSTEM, "SEARCH", (Out.Data != NULL) ? Out.Data : "Search updated.");
      AgentStrBufFree (&Out);
    }

    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/testapi") == 0) {
    AgentUiSetStatus ("Testing API endpoint...", TRUE);
    AgentUiRender ();
    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      EFI_STATUS  TestSt;
      AgentUiSetBusyPump (TRUE);
      TestSt = AgentHttpTestApi (&Ctx->Config, OnHttpStageUpdate, AgentUiPollCancel, NULL, &Out);
      AgentUiSetBusyPump (FALSE);
      AgentUiAppendMessage (EFI_ERROR (TestSt) ? MSG_ERROR : MSG_SYSTEM, "API TEST", Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/models") == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/model") == 0))
  {
    if (!EFI_ERROR (AgentStrBufInit (&Out, 1024))) {
      AgentConfigFormatModels (&Ctx->Config, &Out);
      AgentUiAppendMessage (MSG_SYSTEM, "MODELS", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/reasoning") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/reasoning ", 11) == 0))
  {
    CHAR8    ArgBuf[64];
    CHAR8    *Arg;
    CHAR8    *QuietPtr;
    BOOLEAN  Quiet = FALSE;
    UINT8    Eff   = AGENT_REASONING_OFF;
    CHAR8    Msg[128];

    if (AgentAsciiStriCmp (CmdLine, "/reasoning") == 0) {
      AsciiSPrint (
        Msg,
        sizeof (Msg),
        "Current reasoning effort: %a\nUsage: /reasoning <off|low|medium|high>",
        AgentReasoningEffortLabel (Ctx->Config.ReasoningEffort)
        );
      AgentUiAppendMessage (MSG_SYSTEM, "REASONING", Msg);
      return;
    }

    AsciiSPrint (ArgBuf, sizeof (ArgBuf), "%a", CmdLine + 11);
    Arg = ArgBuf;
    while (*Arg == ' ') {
      Arg++;
    }

    QuietPtr = (CHAR8 *)AgentAsciiStriStr (Arg, "--quiet");
    if (QuietPtr != NULL) {
      Quiet     = TRUE;
      *QuietPtr = '\0';
      while ((QuietPtr > Arg) && (*(QuietPtr - 1) == ' ')) {
        QuietPtr--;
        *QuietPtr = '\0';
      }
    }

    if (*Arg == '\0') {
      AsciiSPrint (
        Msg,
        sizeof (Msg),
        "Current reasoning effort: %a\nUsage: /reasoning <off|low|medium|high>",
        AgentReasoningEffortLabel (Ctx->Config.ReasoningEffort)
        );
      AgentUiAppendMessage (MSG_SYSTEM, "REASONING", Msg);
      return;
    }

    if (AgentParseReasoningEffort (Arg, &Eff)) {
      Ctx->Config.ReasoningEffort = Eff;
      AgentUiUpdateConfig (&Ctx->Config);
      if (!Quiet) {
        AsciiSPrint (
          Msg,
          sizeof (Msg),
          "Reasoning effort -> %a",
          AgentReasoningEffortLabel (Eff)
          );
        AgentUiAppendMessage (MSG_SYSTEM, "REASONING", Msg);
      }
    } else {
      AgentUiAppendMessage (MSG_ERROR, "REASONING", "Invalid level. Use: /reasoning <off|low|medium|high>");
    }

    return;
  }

  if (AgentAsciiStrniCmp (CmdLine, "/model ", 7) == 0) {
    CONST CHAR8  *Sel = CmdLine + 7;
    while (*Sel == ' ') {
      Sel++;
    }

    if (*Sel == '\0') {
      if (!EFI_ERROR (AgentStrBufInit (&Out, 1024))) {
        AgentConfigFormatModels (&Ctx->Config, &Out);
        AgentUiAppendMessage (MSG_SYSTEM, "MODELS", Out.Data);
        AgentStrBufFree (&Out);
      }

      return;
    }

    if (AgentConfigSelectModelByName (&Ctx->Config, Sel)) {
      CHAR8  Msg[192];
      CONST CHAR8  *Prov = (Ctx->Config.ModelCount > 0)
                           ? Ctx->Config.Models[Ctx->Config.ActiveModelIdx].Provider
                           : "default";
      AgentUiUpdateConfig (&Ctx->Config);
      AsciiSPrint (
        Msg,
        sizeof (Msg),
        "Switched AI model -> [%u] %a (%a)\nEndpoint: %a",
        (UINT32)(Ctx->Config.ActiveModelIdx + 1),
        Ctx->Config.Model,
        Prov,
        Ctx->Config.ApiUrl
        );
      AgentUiAppendMessage (MSG_SYSTEM, "MODEL", Msg);
    } else {
      AgentUiAppendMessage (MSG_ERROR, "MODEL", "Model not found. Type /models to see configured models.");
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/display") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/display ", 9) == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/res") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/res ", 5) == 0))
  {
    CONST CHAR8  *Args = "";
    if (AgentAsciiStrniCmp (CmdLine, "/display ", 9) == 0) {
      Args = CmdLine + 9;
    } else if (AgentAsciiStrniCmp (CmdLine, "/res ", 5) == 0) {
      Args = CmdLine + 5;
    }

    if (!EFI_ERROR (AgentStrBufInit (&Out, 1024))) {
      EFI_STATUS  DispSt = AgentUiHandleDisplayCmd (Args, &Out);
      AgentUiAppendMessage (
        EFI_ERROR (DispSt) ? MSG_ERROR : MSG_SYSTEM,
        "DISPLAY",
        (Out.Data != NULL) ? Out.Data : "(no display info)"
        );
      AgentStrBufFree (&Out);
    }

    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/raw") == 0) {
    AgentUiSetRawMode (!AgentUiGetRawMode ());
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "DISPLAY MODE",
      AgentUiGetRawMode () ? "Tool output mode: RAW JSON" : "Tool output mode: PRETTY"
      );
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/theme") == 0) {
    AgentUiSetDarkTheme (!AgentUiGetDarkTheme ());
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "THEME",
      AgentUiGetDarkTheme () ? "Switched UI theme: Dark Mode" : "Switched UI theme: Light Mode"
      );
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/lang") == 0) ||
      (AgentAsciiStrniCmp (CmdLine, "/lang ", 6) == 0))
  {
    CHAR8  Msg[192];

    if (AgentAsciiStrniCmp (CmdLine, "/lang ", 6) == 0) {
      CONST CHAR8  *Arg = AgentTrimAscii ((CHAR8 *)(CmdLine + 6));
      if (AgentAsciiStriCmp (Arg, "list") == 0) {
        AsciiSPrint (
          Msg,
          sizeof (Msg),
          AgentStr (STRING_TOKEN (STR_LANG_LIST_FMT)),
          AgentStrGetLanguage (),
          AgentStrGetSupportedLanguages ()
          );
        AgentUiAppendMessage (MSG_SYSTEM, "LANGUAGE", Msg);
        return;
      }

      if (!AgentUiSetLanguage (Arg)) {
        AsciiSPrint (
          Msg,
          sizeof (Msg),
          AgentStr (STRING_TOKEN (STR_LANG_INVALID_FMT)),
          Arg,
          AgentStrGetSupportedLanguages ()
          );
        AgentUiAppendMessage (MSG_ERROR, "LANGUAGE", Msg);
        return;
      }
    } else {
      AgentStrCycleLanguage ();
      AgentUiSetLanguage (AgentStrGetLanguage ());
    }

    AsciiSPrint (Ctx->Config.Language, sizeof (Ctx->Config.Language), "%a", AgentStrGetLanguage ());
    AsciiSPrint (
      Msg,
      sizeof (Msg),
      AgentStr (STRING_TOKEN (STR_LANG_SWITCHED_FMT)),
      AgentStr (STRING_TOKEN (STR_LANG_SELF_NAME)),
      AgentStrGetLanguage ()
      );
    AgentUiAppendMessage (MSG_SYSTEM, "LANGUAGE", Msg);
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/auto") == 0) {
    AgentUiSetAutoApprove (!AgentUiGetAutoApprove ());
    Ctx->Config.AutoApprove = AgentUiGetAutoApprove ();
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "POLICY",
      Ctx->Config.AutoApprove
        ? "Execution mode: AUTO-RUN (no confirm)"
        : "Execution mode: ASK BEFORE RUN"
      );
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/tools") == 0) {
    if (!EFI_ERROR (AgentStrBufInit (&Out, 1024))) {
      for (Idx = 0; Idx < AgentToolsCount (); Idx++) {
        Def = AgentToolsGet (Idx);
        AgentStrBufAppendFmt (
          &Out,
          "- %a [%a]: %a\n",
          Def->Name,
          (Def->Safety == TOOL_SAFE_READONLY) ? "RO" : ((Def->Safety == TOOL_MUTATING) ? "WRITE" : "HIGH"),
          Def->Description
          );
      }

      AgentUiAppendMessage (MSG_SYSTEM, "UEFI TOOLS", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/config") == 0) {
    Ctx->Config.AutoApprove = AgentUiGetAutoApprove ();
    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentConfigFormatSummary (&Ctx->Config, &Out);
      AgentUiAppendMessage (MSG_SYSTEM, "CONFIG", Out.Data);
      AgentStrBufFree (&Out);
    }

    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/netdebug") == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/net log") == 0))
  {
    CONST CHAR8  *Dbg = AgentNetGetLastDebugLog ();
    if ((Dbg == NULL) || (*Dbg == '\0')) {
      AgentUiSetStatus ("Collecting USB/UEFI debug log...", TRUE);
      AgentUiRender ();
      AgentNetEnsureConnected (&Ctx->Config);
      Dbg = AgentNetGetLastDebugLog ();
    }

    AgentUiAppendMessage (
      MSG_SYSTEM,
      "NET DEBUG (\\EFI\\AiAgent\\netdebug.log)",
      ((Dbg != NULL) && (*Dbg != '\0')) ? Dbg : "(no diagnostic log captured)"
      );
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/swaphttp") == 0) {
    EFI_STATUS   SwapSt = AgentNetSwapHttpDxe ();
    CONST CHAR8  *Dbg   = AgentNetGetLastDebugLog ();
    CHAR8        TitleBuf[96];

    AsciiSPrint (TitleBuf, sizeof (TitleBuf), "SWAP HTTP (%r) -> \\EFI\\AiAgent\\netdebug.log", SwapSt);
    AgentUiAppendMessage (
      EFI_ERROR (SwapSt) ? MSG_ERROR : MSG_SYSTEM,
      TitleBuf,
      ((Dbg != NULL) && (*Dbg != '\0')) ? Dbg : "(no diagnostic log captured)"
      );
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if (AgentAsciiStriCmp (CmdLine, "/swaptls") == 0) {
    EFI_STATUS   SwapSt = AgentNetSwapTlsDxe ();
    CONST CHAR8  *Dbg   = AgentNetGetLastDebugLog ();
    CHAR8        TitleBuf[96];

    AsciiSPrint (TitleBuf, sizeof (TitleBuf), "SWAP TLS (%r) -> \\EFI\\AiAgent\\netdebug.log", SwapSt);
    AgentUiAppendMessage (
      EFI_ERROR (SwapSt) ? MSG_ERROR : MSG_SYSTEM,
      TitleBuf,
      ((Dbg != NULL) && (*Dbg != '\0')) ? Dbg : "(no diagnostic log captured)"
      );
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStriCmp (CmdLine, "/net") == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/net reconnect") == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/reconnect") == 0))
  {
    BOOLEAN  ForceReconn = (AgentAsciiStriCmp (CmdLine, "/reconnect") == 0) ||
                           (AgentAsciiStriCmp (CmdLine, "/net reconnect") == 0);
    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      BOOLEAN  HttpReady  = FALSE;
      BOOLEAN  HasIp      = FALSE;
      BOOLEAN  LinkUp     = FALSE;
      BOOLEAN  DidConnect = FALSE;
      CHAR8    IpCopy[32];

      IpCopy[0] = '\0';
      if (!ForceReconn &&
          !EFI_ERROR (AgentToolsExecute ("net_status", "{}", &Out)) &&
          (Out.Data != NULL))
      {
        AgentNetSelectBestInterface (Out.Data, IpCopy, sizeof (IpCopy), &LinkUp, &HttpReady);
        HasIp = (IpCopy[0] != '\0') && (AsciiStrCmp (IpCopy, "0.0.0.0") != 0);
      }

      if (ForceReconn || !HttpReady || !HasIp) {
        AgentUiSetStatus ("Connecting USB/UEFI network...", TRUE);
        AgentUiRender ();
        AgentUiSetBusyPump (TRUE);
        AgentNetEnsureConnectedEx (&Ctx->Config, FALSE, OnHttpStageUpdate, AgentUiPollCancel, NULL);
        AgentUiSetBusyPump (FALSE);
        DidConnect = TRUE;
      }

      AgentStrBufClear (&Out);
      AgentToolsExecute ("net_status", "{}", &Out);
      if (Out.Data != NULL) {
        AgentNetSelectBestInterface (Out.Data, IpCopy, sizeof (IpCopy), &LinkUp, &HttpReady);
      }

      AgentUiUpdateNetworkTelemetry (IpCopy, LinkUp);
      AppendToolResultToUi ("RESULT net_status", "net_status", Out.Data);
      if (DidConnect) {
        CONST CHAR8  *Dbg = AgentNetGetLastDebugLog ();
        if ((Dbg != NULL) && (*Dbg != '\0')) {
          AgentUiAppendMessage (MSG_SYSTEM, "NET DEBUG (\\EFI\\AiAgent\\netdebug.log)", Dbg);
        }
      }

      AgentStrBufFree (&Out);
    }

    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if (AgentAsciiStrniCmp (CmdLine, "/export", 7) == 0) {
    CONST CHAR8  *PathArg = CmdLine + 7;
    CHAR16       *PathUcs2 = NULL;
    EFI_STATUS   Status;
    while (*PathArg == ' ') {
      PathArg++;
    }

    if (*PathArg == '\0') {
      CHAR8  MsgBuf[192];

      if (Ctx->SessionExportPath[0] == '\0') {
        EFI_TIME  Now;
        STATIC UINT32  mExportSeq = 0;

        ZeroMem (&Now, sizeof (Now));
        if (!EFI_ERROR (gRT->GetTime (&Now, NULL)) && (Now.Year > 0)) {
          AsciiSPrint (
            Ctx->SessionExportPath,
            sizeof (Ctx->SessionExportPath),
            "\\EFI\\AiAgent\\exports\\session_%02u_%04u%02u%02u_%02u%02u%02u.md",
            (UINT32)(Ctx->ActiveSessionSlot + 1),
            (UINT32)Now.Year,
            (UINT32)Now.Month,
            (UINT32)Now.Day,
            (UINT32)Now.Hour,
            (UINT32)Now.Minute,
            (UINT32)Now.Second
            );
        } else {
          mExportSeq++;
          AsciiSPrint (
            Ctx->SessionExportPath,
            sizeof (Ctx->SessionExportPath),
            "\\EFI\\AiAgent\\exports\\session_%02u_%06u.md",
            (UINT32)(Ctx->ActiveSessionSlot + 1),
            mExportSeq
            );
        }
      }

      if (!EFI_ERROR (AgentUtf8ToUcs2 (Ctx->SessionExportPath, &PathUcs2)) && (PathUcs2 != NULL)) {
        Status = AgentUiExportChatMarkdown (PathUcs2);
        FreePool (PathUcs2);
      } else {
        Status = EFI_OUT_OF_RESOURCES;
      }

      if (EFI_ERROR (Status)) {
        AsciiSPrint (MsgBuf, sizeof (MsgBuf), "Failed to write %a (%r)", Ctx->SessionExportPath, Status);
        AgentUiAppendMessage (MSG_ERROR, "EXPORT", MsgBuf);
      } else {
        AsciiSPrint (MsgBuf, sizeof (MsgBuf), "Saved conversation to %a", Ctx->SessionExportPath);
        AgentUiAppendMessage (MSG_SYSTEM, "EXPORT", MsgBuf);
      }
    } else if (!EFI_ERROR (AgentUtf8ToUcs2 (PathArg, &PathUcs2))) {
      CHAR8  MsgBuf[192];

      Status = AgentUiExportChatMarkdown (PathUcs2);
      FreePool (PathUcs2);
      if (EFI_ERROR (Status)) {
        AsciiSPrint (MsgBuf, sizeof (MsgBuf), "Failed to write %a (%r)", PathArg, Status);
        AgentUiAppendMessage (MSG_ERROR, "EXPORT", MsgBuf);
      } else {
        AsciiSPrint (MsgBuf, sizeof (MsgBuf), "Saved conversation to %a", PathArg);
        AgentUiAppendMessage (MSG_SYSTEM, "EXPORT", MsgBuf);
      }
    }

    return;
  }

  if (AgentAsciiStrniCmp (CmdLine, "/run", 4) == 0) {
    CONST CHAR8  *P = CmdLine + 4;
    CHAR8        ToolName[64];
    UINTN        NameLen = 0;
    CONST CHAR8  *ArgsJson;

    while (*P == ' ') {
      P++;
    }

    while ((*P != '\0') && (*P != ' ') && (NameLen + 1 < sizeof (ToolName))) {
      ToolName[NameLen++] = *P++;
    }

    ToolName[NameLen] = '\0';
    while (*P == ' ') {
      P++;
    }

    ArgsJson = (*P != '\0') ? P : "{}";
    if (ToolName[0] == '\0') {
      AgentUiAppendMessage (MSG_ERROR, "USAGE", "Usage: /run <tool_name> [json_args]");
      return;
    }

    Def = AgentToolsFind (ToolName);
    if (Def == NULL) {
      AgentUiAppendMessage (MSG_ERROR, "TOOL", "Unknown tool name. Type /tools to list available tools.");
      return;
    }

    {
      CHAR8                  PolicyReason[128];
      AGENT_POLICY_DECISION  Decision = AgentPolicyEvaluate (
                                          &Ctx->Config,
                                          AgentUiGetAutoApprove (),
                                          Def,
                                          ArgsJson,
                                          PolicyReason,
                                          sizeof (PolicyReason)
                                          );
      if (Decision == AGENT_DECISION_DENY) {
        AgentUiAppendMessage (MSG_ERROR, "POLICY", (PolicyReason[0] != '\0') ? PolicyReason : "Blocked by policy");
        return;
      }

      if (Decision == AGENT_DECISION_ASK) {
        if (!AgentUiConfirmAction (Def->Name, SafetyLabelStr (Def->Safety), ArgsJson)) {
          AgentUiAppendMessage (MSG_SYSTEM, "SAFETY GATE", "Action cancelled by user.");
          return;
        }
      }
    }

    AgentUiSetActiveTool (Def->Name);
    AgentUiSetStatus ("Executing tool...", TRUE);
    AgentUiRender ();

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      CHAR8  ResultTitle[96];
      AgentToolsExecute (Def->Name, ArgsJson, &Out);
      AsciiSPrint (ResultTitle, sizeof (ResultTitle), "RESULT %a", Def->Name);
      AppendToolResultToUi (ResultTitle, Def->Name, Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentUiSetActiveTool (NULL);
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStrniCmp (CmdLine, "/lua ", 5) == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/lua") == 0))
  {
    CONST CHAR8   *P = CmdLine + 4;
    AGENT_STRBUF  JsonArg;

    while (*P == ' ') {
      P++;
    }

    if (*P == '\0') {
      AgentUiAppendMessage (MSG_ERROR, "USAGE", "Usage: /lua <lua_5_4_code>");
      return;
    }

    if (EFI_ERROR (AgentStrBufInit (&JsonArg, 128))) {
      return;
    }

    AgentStrBufAppend (&JsonArg, "{\"code\":");
    JsonEscapeAppend (&JsonArg, P);
    AgentStrBufAppendFmt (&JsonArg, ",\"read_only\":%a}", Ctx->Config.ReadOnlyMode ? "true" : "false");

    AgentUiSetActiveTool ("lua_exec");
    AgentUiSetStatus ("Running Lua 5.4...", TRUE);
    AgentUiRender ();

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentToolsExecute ("lua_exec", JsonArg.Data, &Out);
      AppendToolResultToUi ("RESULT lua_exec", "lua_exec", Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentStrBufFree (&JsonArg);
    AgentUiSetActiveTool (NULL);
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStrniCmp (CmdLine, "/luafile ", 9) == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/luafile") == 0))
  {
    CONST CHAR8   *P = CmdLine + 8;
    CHAR8         PathBuf[256];
    UINTN         PathLen = 0;
    AGENT_STRBUF  JsonArg;
    BOOLEAN       FirstArg = TRUE;

    while (*P == ' ') {
      P++;
    }

    while ((*P != '\0') && (*P != ' ') && (PathLen + 1 < sizeof (PathBuf))) {
      PathBuf[PathLen++] = *P++;
    }

    PathBuf[PathLen] = '\0';
    if (PathLen == 0) {
      AgentUiAppendMessage (MSG_ERROR, "USAGE", "Usage: /luafile <esp_or_fsN_path> [args...]");
      return;
    }

    if (EFI_ERROR (AgentStrBufInit (&JsonArg, 160))) {
      return;
    }

    AgentStrBufAppend (&JsonArg, "{\"script_path\":");
    JsonEscapeAppend (&JsonArg, PathBuf);
    AgentStrBufAppend (&JsonArg, ",\"args\":[");
    while (*P != '\0') {
      CHAR8  Tok[128];
      UINTN  TLen = 0;
      while (*P == ' ') P++;
      if (*P == '\0') break;
      while ((*P != '\0') && (*P != ' ') && (TLen + 1 < sizeof (Tok))) {
        Tok[TLen++] = *P++;
      }

      Tok[TLen] = '\0';
      if (!FirstArg) AgentStrBufAppendChar (&JsonArg, ',');
      FirstArg = FALSE;
      JsonEscapeAppend (&JsonArg, Tok);
    }

    AgentStrBufAppendFmt (&JsonArg, "],\"read_only\":%a}", Ctx->Config.ReadOnlyMode ? "true" : "false");

    AgentUiSetActiveTool ("lua_exec");
    AgentUiSetStatus ("Running Lua script...", TRUE);
    AgentUiRender ();

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentToolsExecute ("lua_exec", JsonArg.Data, &Out);
      AppendToolResultToUi ("RESULT lua_exec", "lua_exec", Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentStrBufFree (&JsonArg);
    AgentUiSetActiveTool (NULL);
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStrniCmp (CmdLine, "/cc ", 4) == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/cc") == 0))
  {
    CONST CHAR8   *P = CmdLine + 3;
    CHAR8         SrcPath[260];
    CHAR8         OutPath[260];
    UINTN         SLen = 0;
    UINTN         OLen = 0;
    AGENT_STRBUF  JsonArg;
    AGENT_STRBUF  Out;

    while ((*P == ' ') || (*P == '\t')) P++;
    while ((*P != '\0') && (*P != ' ') && (*P != '\t') && (SLen + 1 < sizeof (SrcPath))) {
      SrcPath[SLen++] = *P++;
    }
    SrcPath[SLen] = '\0';

    while ((*P == ' ') || (*P == '\t')) P++;
    while ((*P != '\0') && (*P != ' ') && (*P != '\t') && (OLen + 1 < sizeof (OutPath))) {
      OutPath[OLen++] = *P++;
    }
    OutPath[OLen] = '\0';

    if (SrcPath[0] == '\0') {
      AgentUiAppendMessage (MSG_ERROR, "USAGE", "Usage: /cc <source.c> [output.efi]");
      return;
    }

    if (EFI_ERROR (AgentStrBufInit (&JsonArg, 512))) {
      return;
    }

    AgentStrBufAppend (&JsonArg, "{\"source_path\":");
    JsonEscapeAppend (&JsonArg, SrcPath);
    if (OutPath[0] != '\0') {
      AgentStrBufAppend (&JsonArg, ",\"output_path\":");
      JsonEscapeAppend (&JsonArg, OutPath);
    }
    AgentStrBufAppend (&JsonArg, "}");

    AgentUiSetActiveTool ("c_compile");
    AgentUiSetStatus ("Compiling C (TinyCC)...", TRUE);
    AgentUiRender ();

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentToolsExecute ("c_compile", JsonArg.Data, &Out);
      AppendToolResultToUi ("RESULT c_compile", "c_compile", Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentStrBufFree (&JsonArg);
    AgentUiSetActiveTool (NULL);
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStrniCmp (CmdLine, "/crun ", 6) == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/crun") == 0))
  {
    CONST CHAR8   *P = CmdLine + 5;
    UINTN         Len;
    BOOLEAN       IsPath = FALSE;
    AGENT_STRBUF  JsonArg;
    AGENT_STRBUF  Out;

    while ((*P == ' ') || (*P == '\t')) P++;
    if (*P == '\0') {
      AgentUiAppendMessage (MSG_ERROR, "USAGE", "Usage: /crun <source.c | inline_c_code>");
      return;
    }

    Len = AsciiStrLen (P);
    if (((*P == '\\') || (*P == '/') || (AgentAsciiStrniCmp (P, "fs", 2) == 0)) ||
        ((Len >= 2) && (AgentAsciiStriCmp (P + Len - 2, ".c") == 0) && (AgentAsciiStrStr (P, "{") == NULL)))
    {
      IsPath = TRUE;
    }

    if (EFI_ERROR (AgentStrBufInit (&JsonArg, Len + 128))) {
      return;
    }

    AgentStrBufAppend (&JsonArg, IsPath ? "{\"source_path\":" : "{\"code\":");
    JsonEscapeAppend (&JsonArg, P);
    AgentStrBufAppend (&JsonArg, ",\"run\":true}");

    AgentUiSetActiveTool ("c_compile");
    AgentUiSetStatus ("Compiling & running C...", TRUE);
    AgentUiRender ();

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentToolsExecute ("c_compile", JsonArg.Data, &Out);
      AppendToolResultToUi ("RESULT c_compile", "c_compile", Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentStrBufFree (&JsonArg);
    AgentUiSetActiveTool (NULL);
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  if ((AgentAsciiStrniCmp (CmdLine, "/efirun ", 8) == 0) ||
      (AgentAsciiStriCmp (CmdLine, "/efirun") == 0))
  {
    CONST CHAR8   *P = CmdLine + 7;
    CHAR8         EfiPath[260];
    UINTN         PLen = 0;
    AGENT_STRBUF  JsonArg;
    AGENT_STRBUF  Out;

    while ((*P == ' ') || (*P == '\t')) P++;
    while ((*P != '\0') && (*P != ' ') && (*P != '\t') && (PLen + 1 < sizeof (EfiPath))) {
      EfiPath[PLen++] = *P++;
    }
    EfiPath[PLen] = '\0';
    while ((*P == ' ') || (*P == '\t')) P++;

    if (EfiPath[0] == '\0') {
      AgentUiAppendMessage (MSG_ERROR, "USAGE", "Usage: /efirun <path.efi> [args...]");
      return;
    }

    if (EFI_ERROR (AgentStrBufInit (&JsonArg, 512))) {
      return;
    }

    AgentStrBufAppend (&JsonArg, "{\"path\":");
    JsonEscapeAppend (&JsonArg, EfiPath);
    if (*P != '\0') {
      AgentStrBufAppend (&JsonArg, ",\"args\":");
      JsonEscapeAppend (&JsonArg, P);
    }
    AgentStrBufAppend (&JsonArg, "}");

    AgentUiSetActiveTool ("efi_run");
    AgentUiSetStatus ("Running EFI image...", TRUE);
    AgentUiRender ();

    if (!EFI_ERROR (AgentStrBufInit (&Out, 512))) {
      AgentToolsExecute ("efi_run", JsonArg.Data, &Out);
      AppendToolResultToUi ("RESULT efi_run", "efi_run", Out.Data);
      AgentStrBufFree (&Out);
    }

    AgentStrBufFree (&JsonArg);
    AgentUiSetActiveTool (NULL);
    AgentUiSetStatus ("READY", FALSE);
    return;
  }

  AgentUiAppendMessage (MSG_ERROR, "COMMAND", "Unknown slash command. Type /help for available commands.");
}

STATIC
VOID
EFIAPI
OnTccStageUpdate (
  IN CONST CHAR8  *StageText
  )
{
  if ((StageText != NULL) && (*StageText != '\0')) {
    AgentUiSetStatus (StageText, TRUE);
    AgentUiRender ();
  }
}

EFI_STATUS
AgentCoreInit (
  OUT AGENT_CORE_CTX      *Ctx,
  IN  CONST AGENT_CONFIG  *Config
  )
{
  if ((Ctx == NULL) || (Config == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Ctx, sizeof (AGENT_CORE_CTX));
  CopyMem (&Ctx->Config, Config, sizeof (AGENT_CONFIG));
  CopyAsciiSafeCore (Ctx->DefaultSystemPrompt, sizeof (Ctx->DefaultSystemPrompt), Config->SystemPrompt);
  AgentPolicyInitFromConfig (&Ctx->Config);
  AgentTccSetStageCallback (OnTccStageUpdate);
  LoadRulesMemoryAndSkills (Ctx);
  Ctx->ActiveSessionSlot = AgentSessionPickNextSlot ();
  SyncSessionsToUi (Ctx);
  AppendHistoryMessage (Ctx, LLM_ROLE_SYSTEM, Ctx->Config.SystemPrompt, NULL, NULL, NULL, 0);
  RebuildEffectiveSystemPrompt (Ctx);
  return EFI_SUCCESS;
}

VOID
AgentCoreShutdown (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  UINTN  Idx;

  if (Ctx == NULL) {
    return;
  }

  AutoSaveSessionIfNeeded (Ctx);
  AgentTccSetStageCallback (NULL);
  AgentAuditShutdown ();

  if (Ctx->RulesText != NULL) {
    FreePool (Ctx->RulesText);
    Ctx->RulesText = NULL;
  }

  if (Ctx->MemoryText != NULL) {
    FreePool (Ctx->MemoryText);
    Ctx->MemoryText = NULL;
  }

  for (Idx = 0; Idx < Ctx->HistoryCount; Idx++) {
    AgentLlmFreeMessage (&Ctx->History[Idx]);
  }

  Ctx->HistoryCount = 0;
}

VOID
AgentCoreProcessInput (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     CONST CHAR8     *UserInput
  )
{
  if ((Ctx == NULL) || (UserInput == NULL) || (*UserInput == '\0')) {
    return;
  }

  if (UserInput[0] == '/') {
    HandleSlashCommand (Ctx, UserInput);
    return;
  }

  CopyAsciiSafeCore (Ctx->LastUserPrompt, sizeof (Ctx->LastUserPrompt), UserInput);
  Ctx->RecentCallCount = 0;
  Ctx->RecentCallWrite = 0;
  ZeroMem (Ctx->RecentCalls, sizeof (Ctx->RecentCalls));
  AgentUiAppendMessage (MSG_USER, "YOU", UserInput);
  AppendHistoryMessage (Ctx, LLM_ROLE_USER, UserInput, NULL, NULL, NULL, 0);
  SaveSessionCheckpoint (Ctx, TRUE);

  if (!EnsureApiKeyReady (Ctx)) {
    return;
  }

  RunAgentReActLoop (Ctx);
}

STATIC
BOOLEAN
EnsureApiKeyReady (
  IN AGENT_CORE_CTX  *Ctx
  )
{
  if (Ctx->Config.ApiKey[0] == '\0') {
    BOOLEAN  IsLocal = (AgentAsciiStriStr (Ctx->Config.ApiUrl, "10.0.2.2") != NULL) ||
                       (AgentAsciiStriStr (Ctx->Config.ApiUrl, "127.0.0.1") != NULL) ||
                       (AgentAsciiStriStr (Ctx->Config.HttpProxy, "10.0.2.2") != NULL) ||
                       (AgentAsciiStriStr (Ctx->Config.HttpProxy, "127.0.0.1") != NULL);
    if (!IsLocal) {
      AgentUiAppendMessage (
        MSG_ERROR,
        "CONFIG REQUIRED",
        "api_key is empty in \\EFI\\AiAgent\\agent.ini. Edit agent.ini to call public HTTPS APIs, "
        "or use /run <tool> to inspect hardware offline."
        );
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
VOID
RunAgentReActLoop (
  IN OUT AGENT_CORE_CTX  *Ctx
  )
{
  UINT32                Step;
  LLM_CHAT_RESULT       LlmRes;
  EFI_STATUS            Status;
  CHAR8                 StatusBuf[64];
  UINTN                 Idx;
  CONST AGENT_TOOL_DEF  *Def;
  AGENT_STRBUF          ToolOut;
  CHAR8                 TitleBuf[96];
  BOOLEAN               StoppedByUser = FALSE;
  UINT32                ConsecLoopGuards = 0;
  BOOLEAN               LoopBreakerTripped = FALSE;

  for (Step = 1; Step <= Ctx->Config.MaxSteps; Step++) {
    if (AgentUiPollCancel (NULL)) {
      StoppedByUser = TRUE;
      break;
    }

    {
      UINTN  ActiveStart;
      UINTN  ActiveMsgs;

      while ((Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES - 8U) && (GetActiveHistoryStartIdx (Ctx) > 1U)) {
        UINTN  PrevCount = Ctx->HistoryCount;
        EvictOldestAtomicGroup (Ctx);
        if (Ctx->HistoryCount >= PrevCount) {
          break;
        }
      }

      ActiveStart = GetActiveHistoryStartIdx (Ctx);
      ActiveMsgs  = (Ctx->HistoryCount > ActiveStart) ? (Ctx->HistoryCount - ActiveStart) : 0U;
      if (Ctx->Config.AutoCompact &&
          (ActiveMsgs > 4U) &&
          ((ComputeHistoryTotalBytes (Ctx) > GetContextMaxBytes (Ctx)) ||
           (ActiveMsgs >= 120U)))
      {
        CHAR8  CompactReport[192];
        CompactReport[0] = '\0';
        if (CompactConversationHistory (Ctx, NULL, TRUE, FALSE, CompactReport, sizeof (CompactReport))) {
          AgentUiAppendMessage (MSG_SYSTEM, "AUTO-COMPACT", CompactReport);
        }
      }
    }

    AsciiSPrint (StatusBuf, sizeof (StatusBuf), "Thinking (Step %u/%u)...", Step, Ctx->Config.MaxSteps);
    AgentUiSetStatus (StatusBuf, TRUE);
    AgentUiRender ();

    SanitizeHistoryBeforeRequest (Ctx);
    ZeroMem (&LlmRes, sizeof (LlmRes));
    {
      STREAM_UI_CTX  StreamCtx;
      LLM_MESSAGE    *LlmSlice  = NULL;
      UINTN          SliceCount = 0;

      ZeroMem (&StreamCtx, sizeof (StreamCtx));
      StreamCtx.Model = Ctx->Config.Model;
      if (Ctx->Config.StreamEnabled) {
        gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &StreamCtx.RenderTimer);
      }

      LlmSlice = BuildActiveLlmSlice (Ctx, &SliceCount);
      AgentRuntimeLog (
        "LLM_REQ",
        "step=%u msgs=%u model=%a stream=%u",
        (UINT32)Step,
        (UINT32)((LlmSlice != NULL) ? SliceCount : Ctx->HistoryCount),
        Ctx->Config.Model,
        Ctx->Config.StreamEnabled ? 1U : 0U
        );
      AgentUiSetBusyPump (TRUE);
      Status = AgentLlmChatStream (
                 &Ctx->Config,
                 (LlmSlice != NULL) ? LlmSlice : Ctx->History,
                 (LlmSlice != NULL) ? SliceCount : Ctx->HistoryCount,
                 OnHttpStageUpdate,
                 AgentUiPollCancel,
                 NULL,
                 Ctx->Config.StreamEnabled ? OnLlmStreamDelta : NULL,
                 Ctx->Config.StreamEnabled ? &StreamCtx : NULL,
                 TRUE,
                 &LlmRes
                 );
      AgentUiSetBusyPump (FALSE);
      AgentRuntimeLog (
        "LLM_RESP",
        "status=%r ok=%u tools=%u tokens=%u err=%a",
        Status,
        LlmRes.Success ? 1U : 0U,
        (UINT32)LlmRes.ToolCallCount,
        (UINT32)LlmRes.TotalTokens,
        LlmRes.ErrorMessage
        );
      if (LlmSlice != NULL) {
        FreePool (LlmSlice);
      }
      if (StreamCtx.RenderTimer != NULL) {
        gBS->SetTimer (StreamCtx.RenderTimer, TimerCancel, 0);
        gBS->CloseEvent (StreamCtx.RenderTimer);
        StreamCtx.RenderTimer = NULL;
      }

      if ((LlmRes.ReasoningText != NULL) && (LlmRes.ReasoningText[0] != '\0')) {
        if (StreamCtx.ReasonStarted) {
          AgentUiUpdateLastMessage (MSG_REASONING, "THINKING", LlmRes.ReasoningText);
        } else {
          AgentUiAppendMessage (MSG_REASONING, "THINKING", LlmRes.ReasoningText);
        }

        AgentUiCollapseLastByRole (MSG_REASONING, 6);
      }

      if (LlmRes.TotalTokens > 0) {
        Ctx->SessionTotalTokens += (UINT64)LlmRes.TotalTokens;
      }

      if (EFI_ERROR (Status) || !LlmRes.Success) {
        if ((Status == EFI_ABORTED) ||
            AgentUiPollCancel (NULL) ||
            (AgentAsciiStriStr (LlmRes.ErrorMessage, "cancelled") != NULL))
        {
          StoppedByUser = TRUE;
        } else {
          CHAR8        ErrDisp[640];
          CONST CHAR8  *RawErr = (LlmRes.ErrorMessage[0] != '\0') ? LlmRes.ErrorMessage : "Request failed";

          if (AgentAsciiStriStr (RawErr, "/continue") != NULL) {
            AsciiSPrint (ErrDisp, sizeof (ErrDisp), "%a", RawErr);
          } else {
            AsciiSPrint (
              ErrDisp,
              sizeof (ErrDisp),
              "%a\nTip: use /continue to resume without re-running tools, or /retry to restart.",
              RawErr
              );
          }

          AgentUiAppendMessage (
            MSG_ERROR,
            "LLM ERROR",
            ErrDisp
            );
          SaveSessionCheckpoint (Ctx, FALSE);
        }

        AgentLlmFreeResult (&LlmRes);
        break;
      }

      if (LlmRes.ToolCallCount == 0) {
        if ((LlmRes.AssistantText != NULL) && (LlmRes.AssistantText[0] != '\0')) {
          if (StreamCtx.ContentStarted) {
            AgentUiUpdateLastMessage (MSG_AI, Ctx->Config.Model, LlmRes.AssistantText);
          } else {
            AgentUiAppendMessage (MSG_AI, Ctx->Config.Model, LlmRes.AssistantText);
          }

          AppendHistoryMessage (Ctx, LLM_ROLE_ASSISTANT, LlmRes.AssistantText, NULL, NULL, NULL, 0);
        } else if (!StreamCtx.ContentStarted) {
          AgentUiAppendMessage (MSG_AI, Ctx->Config.Model, "(empty response)");
        }

        AgentLlmFreeResult (&LlmRes);
        break;
      }

      // Assistant requested one or more UEFI tool calls.
      if ((LlmRes.AssistantText != NULL) && (LlmRes.AssistantText[0] != '\0')) {
        if (StreamCtx.ContentStarted) {
          AgentUiUpdateLastMessage (MSG_AI, Ctx->Config.Model, LlmRes.AssistantText);
        } else {
          AgentUiAppendMessage (MSG_AI, Ctx->Config.Model, LlmRes.AssistantText);
        }
      }
    }

    AppendHistoryMessage (
      Ctx,
      LLM_ROLE_ASSISTANT,
      LlmRes.AssistantText,
      NULL,
      NULL,
      LlmRes.ToolCalls,
      LlmRes.ToolCallCount
      );
    SaveSessionCheckpoint (Ctx, FALSE);

    for (Idx = 0; Idx < LlmRes.ToolCallCount; Idx++) {
      LLM_TOOL_CALL  *Tc = &LlmRes.ToolCalls[Idx];
      if (AgentUiPollCancel (NULL)) {
        StoppedByUser = TRUE;
        break;
      }

      AsciiSPrint (TitleBuf, sizeof (TitleBuf), "CALL %a", (Tc->Name != NULL) ? Tc->Name : "?");
      if (AgentUiGetRawMode ()) {
        AgentUiAppendMessage (
          MSG_TOOL_CALL,
          TitleBuf,
          (Tc->ArgumentsJson != NULL) ? Tc->ArgumentsJson : "{}"
          );
      } else {
        AGENT_STRBUF  PrettyArgs;
        if (!EFI_ERROR (AgentStrBufInit (&PrettyArgs, 128))) {
          AgentFormatToolArgsPretty (Tc->ArgumentsJson, &PrettyArgs);
          AgentUiAppendMessage (
            MSG_TOOL_CALL,
            TitleBuf,
            (PrettyArgs.Data != NULL) ? PrettyArgs.Data : "{}"
            );
          AgentStrBufFree (&PrettyArgs);
        } else {
          AgentUiAppendMessage (
            MSG_TOOL_CALL,
            TitleBuf,
            (Tc->ArgumentsJson != NULL) ? Tc->ArgumentsJson : "{}"
            );
        }
      }

      Def = AgentToolsFind (Tc->Name);
      AgentUiSetActiveTool (Tc->Name);
      AsciiSPrint (StatusBuf, sizeof (StatusBuf), "Executing %a...", (Tc->Name != NULL) ? Tc->Name : "tool");
      AgentUiSetStatus (StatusBuf, TRUE);
      AgentUiRender ();

      if (EFI_ERROR (AgentStrBufInit (&ToolOut, 512))) {
        AppendHistoryMessage (Ctx, LLM_ROLE_TOOL, "{\"error\":\"Out of memory\"}", Tc->Id, Tc->Name, NULL, 0);
        AgentUiSetActiveTool (NULL);
        continue;
      }

      if (Def == NULL) {
        ConsecLoopGuards = 0;
        AgentStrBufAppendFmt (&ToolOut, "{\"error\":\"Unknown tool %a\"}", (Tc->Name != NULL) ? Tc->Name : "");
      } else if (LoopBreakerTripped) {
        AgentStrBufAppend (&ToolOut, "{\"error\":\"LOOP_GUARD: circuit breaker tripped\"}");
      } else if (CheckAndRecordLoopGuard (Ctx, Tc->Name, Tc->ArgumentsJson, FALSE, FALSE, FALSE)) {
        ConsecLoopGuards++;
        if (ConsecLoopGuards >= 3U) {
          LoopBreakerTripped = TRUE;
          AgentUiAppendMessage (MSG_SYSTEM, "LOOP GUARD", "Circuit breaker tripped after repeated identical tool calls; summarizing.");
          AgentStrBufAppend (&ToolOut, "{\"error\":\"LOOP_GUARD: circuit breaker tripped\"}");
        } else {
          AgentUiAppendMessage (MSG_SYSTEM, "LOOP GUARD", "Intercepted repeated identical tool call to prevent stalling.");
          AgentStrBufAppendFmt (
            &ToolOut,
            "{\"error\":\"LOOP_GUARD: You repeated identical call %a with the same arguments. Do NOT repeat it again -- vary parameters, try a different tool, or summarize verified findings.\"}",
            (Tc->Name != NULL) ? Tc->Name : "tool"
            );
        }
      } else {
        CHAR8                  PolicyReason[128];
        AGENT_POLICY_DECISION  Decision = AgentPolicyEvaluate (
                                            &Ctx->Config,
                                            AgentUiGetAutoApprove (),
                                            Def,
                                            Tc->ArgumentsJson,
                                            PolicyReason,
                                            sizeof (PolicyReason)
                                            );
        ConsecLoopGuards = 0;
        if (Decision == AGENT_DECISION_DENY) {
          AgentStrBufAppendFmt (&ToolOut, "{\"error\":\"%a\"}", (PolicyReason[0] != '\0') ? PolicyReason : "Blocked by policy");
        } else if ((Decision == AGENT_DECISION_ASK) &&
                   !AgentUiConfirmAction (
                      Def->Name,
                      SafetyLabelStr (Def->Safety),
                      (Tc->ArgumentsJson != NULL) ? Tc->ArgumentsJson : "{}"
                      ))
        {
          AgentStrBufAppend (&ToolOut, "{\"error\":\"User denied tool execution\"}");
        } else {
          BOOLEAN     CanPumpTool  = (AgentAsciiStriCmp (Tc->Name, "efi_run") != 0) &&
                                     (AgentAsciiStriCmp (Tc->Name, "c_compile") != 0);
          EFI_STATUS  ExecSt;
          BOOLEAN     HadErr;
          BOOLEAN     MutatedState;

          AgentRuntimeLog (
            "TOOL_PRE",
            "name=%a args_len=%u",
            (Tc->Name != NULL) ? Tc->Name : "?",
            (Tc->ArgumentsJson != NULL) ? (UINT32)AsciiStrLen (Tc->ArgumentsJson) : 0U
            );
          if ((Tc->ArgumentsJson != NULL) && (*Tc->ArgumentsJson != '\0') &&
              (AgentAsciiStriCmp (Tc->Name, "c_compile") != 0) &&
              (AgentAsciiStriCmp (Tc->Name, "lua_exec") != 0))
          {
            AgentRuntimeLogBlock ("TOOL_ARGS", (Tc->Name != NULL) ? Tc->Name : "args", Tc->ArgumentsJson, 512U);
          }

          if (CanPumpTool) {
            AgentUiSetBusyPump (TRUE);
          }

          ExecSt = AgentToolsExecute (Tc->Name, Tc->ArgumentsJson, &ToolOut);
          if (CanPumpTool) {
            AgentUiSetBusyPump (FALSE);
          }

          HadErr       = EFI_ERROR (ExecSt) || ((ToolOut.Data != NULL) && (AgentAsciiStrStr (ToolOut.Data, "\"error\":") != NULL));
          AgentRuntimeLog (
            "TOOL_POST",
            "name=%a status=%r out_len=%u err=%u",
            (Tc->Name != NULL) ? Tc->Name : "?",
            ExecSt,
            (UINT32)ToolOut.Length,
            HadErr ? 1U : 0U
            );
          MutatedState = (Def->Safety != TOOL_SAFE_READONLY);
          CheckAndRecordLoopGuard (Ctx, Tc->Name, Tc->ArgumentsJson, TRUE, HadErr, MutatedState);
          if ((AgentAsciiStriCmp (Tc->Name, "memory_save") == 0) && !HadErr) {
            LoadRulesMemoryAndSkills (Ctx);
            RebuildEffectiveSystemPrompt (Ctx);
          } else if (AgentAsciiStriCmp (Tc->Name, "plan_update") == 0) {
            RebuildEffectiveSystemPrompt (Ctx);
          }
        }
      }

      AsciiSPrint (TitleBuf, sizeof (TitleBuf), "RESULT %a", (Tc->Name != NULL) ? Tc->Name : "?");
      AppendToolResultToUi (TitleBuf, Tc->Name, ToolOut.Data);
      AppendHistoryMessage (Ctx, LLM_ROLE_TOOL, ToolOut.Data, Tc->Id, Tc->Name, NULL, 0);
      SaveSessionCheckpoint (Ctx, FALSE);
      AgentStrBufFree (&ToolOut);
      AgentUiSetActiveTool (NULL);
    }

    AgentLlmFreeResult (&LlmRes);
    if (StoppedByUser) {
      SanitizeHistoryBeforeRequest (Ctx);
      break;
    }

    if (LoopBreakerTripped || (Step == Ctx->Config.MaxSteps)) {
      CONST CHAR8  *SummaryHint = LoopBreakerTripped
        ? "Loop guard tripped after repeated identical tool calls. Do NOT invoke tools; "
          "summarize verified findings so far clearly for the user."
        : "Maximum tool-call steps reached. Do NOT invoke any more tools or output XML/DSML tool markup. "
          "Summarize all verified findings so far clearly for the user.";

      AgentUiSetStatus ("Summarizing findings...", TRUE);
      AgentUiRender ();
      {
        UINTN  ActiveStart;
        UINTN  ActiveMsgs;

        while ((Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES - 8U) && (GetActiveHistoryStartIdx (Ctx) > 1U)) {
          UINTN  PrevCount = Ctx->HistoryCount;
          EvictOldestAtomicGroup (Ctx);
          if (Ctx->HistoryCount >= PrevCount) {
            break;
          }
        }

        ActiveStart = GetActiveHistoryStartIdx (Ctx);
        ActiveMsgs  = (Ctx->HistoryCount > ActiveStart) ? (Ctx->HistoryCount - ActiveStart) : 0U;
        if (Ctx->Config.AutoCompact &&
            (ActiveMsgs > 4U) &&
            ((ComputeHistoryTotalBytes (Ctx) > GetContextMaxBytes (Ctx)) ||
             (ActiveMsgs >= 120U)))
        {
          CHAR8  CompactReport[192];
          CompactReport[0] = '\0';
          if (CompactConversationHistory (Ctx, NULL, TRUE, FALSE, CompactReport, sizeof (CompactReport))) {
            AgentUiAppendMessage (MSG_SYSTEM, "AUTO-COMPACT", CompactReport);
          }
        }
      }

      SanitizeHistoryBeforeRequest (Ctx);
      while ((Ctx->HistoryCount >= AGENT_MAX_HISTORY_MESSAGES) && (Ctx->HistoryCount > 2)) {
        UINTN  PrevCount = Ctx->HistoryCount;
        EvictOldestAtomicGroup (Ctx);
        if (Ctx->HistoryCount >= PrevCount) {
          break;
        }
      }

      AppendHistoryMessage (Ctx, LLM_ROLE_USER, SummaryHint, NULL, NULL, NULL, 0);
      ZeroMem (&LlmRes, sizeof (LlmRes));
      {
        UINTN        SliceCount = 0;
        LLM_MESSAGE  *LlmSlice  = BuildActiveLlmSlice (Ctx, &SliceCount);
        AgentUiSetBusyPump (TRUE);
        Status = AgentLlmChatEx (
                   &Ctx->Config,
                   (LlmSlice != NULL) ? LlmSlice : Ctx->History,
                   (LlmSlice != NULL) ? SliceCount : Ctx->HistoryCount,
                   OnHttpStageUpdate,
                   AgentUiPollCancel,
                   NULL,
                   FALSE,
                   &LlmRes
                   );
        AgentUiSetBusyPump (FALSE);
        if (LlmSlice != NULL) {
          FreePool (LlmSlice);
        }
      }

      if (LlmRes.TotalTokens > 0) {
        Ctx->SessionTotalTokens += (UINT64)LlmRes.TotalTokens;
      }

      if ((Ctx->HistoryCount > 1) &&
          (Ctx->History[Ctx->HistoryCount - 1].Role == LLM_ROLE_USER) &&
          (Ctx->History[Ctx->HistoryCount - 1].Content != NULL) &&
          (AsciiStrCmp (Ctx->History[Ctx->HistoryCount - 1].Content, SummaryHint) == 0))
      {
        DropHistoryRange (Ctx, Ctx->HistoryCount - 1, 1);
      }

      if (!EFI_ERROR (Status) && LlmRes.Success &&
          (LlmRes.AssistantText != NULL) && (LlmRes.AssistantText[0] != '\0'))
      {
        AgentUiAppendMessage (MSG_AI, Ctx->Config.Model, LlmRes.AssistantText);
        AppendHistoryMessage (Ctx, LLM_ROLE_ASSISTANT, LlmRes.AssistantText, NULL, NULL, NULL, 0);
      } else {
        AgentUiAppendMessage (
          MSG_SYSTEM,
          LoopBreakerTripped ? "LOOP GUARD" : "LIMIT",
          LoopBreakerTripped
            ? "Stopped after repeated identical tool calls."
            : "Reached max_steps limit for this turn. Type 'continue' to keep investigating."
          );
      }

      AgentLlmFreeResult (&LlmRes);
      break;
    }
  }

  if (StoppedByUser) {
    AgentUiAppendMessage (
      MSG_SYSTEM,
      "STOPPED",
      AgentStr (STRING_TOKEN (STR_AGENT_STOPPED))
      );
  }

  AutoSaveSessionIfNeeded (Ctx);
  AgentUiSetActiveTool (NULL);
  AgentUiSetStatus ("READY", FALSE);
}
