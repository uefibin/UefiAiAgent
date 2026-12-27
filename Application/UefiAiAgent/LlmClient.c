/** @file
  OpenAI-compatible Chat Completions & Tool-Calling client.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentLlm.h"
#include "AgentJson.h"
#include "AgentTools.h"
#include "AgentStrings.h"

STATIC
CONST CHAR8 *
SkipDsmlDelims (
  IN  CONST CHAR8  *P,
  OUT UINTN        *OutCount
  )
{
  UINTN  Count = 0;

  while ((P != NULL) && (*P != '\0')) {
    if ((*P == ' ') || (*P == '\t') || (*P == '|')) {
      P++;
      Count++;
    } else if (((UINT8)P[0] == 0xEF) && ((UINT8)P[1] == 0xBD) && ((UINT8)P[2] == 0x9C)) {
      P += 3;
      Count++;
    } else {
      break;
    }
  }

  if (OutCount != NULL) {
    *OutCount = Count;
  }

  return P;
}

STATIC
BOOLEAN
IsDsmlTagBoundary (
  IN CHAR8  Ch
  )
{
  return (Ch == ' ') || (Ch == '\t') || (Ch == '\r') || (Ch == '\n') || (Ch == '>') || (Ch == '/');
}

STATIC
BOOLEAN
MatchDsmlPrefixOnly (
  IN CONST CHAR8  *P
  )
{
  CONST CHAR8  *Cur;
  UINTN        DelimCnt = 0;

  if ((P == NULL) || (P[0] != '<')) {
    return FALSE;
  }

  Cur = P + 1;
  if (*Cur == '/') {
    Cur++;
  }

  Cur = SkipDsmlDelims (Cur, &DelimCnt);
  if ((DelimCnt == 0) || (AgentAsciiStrniCmp (Cur, "DSML", 4) != 0)) {
    return FALSE;
  }

  Cur = SkipDsmlDelims (Cur + 4, &DelimCnt);
  return (DelimCnt > 0);
}

STATIC
BOOLEAN
MatchDsmlTag (
  IN  CONST CHAR8  *P,
  IN  CONST CHAR8  *ExpectedTag OPTIONAL,
  OUT BOOLEAN      *OutIsClose  OPTIONAL,
  OUT CONST CHAR8  **OutAttrStart OPTIONAL,
  OUT CONST CHAR8  **OutAfterGt OPTIONAL
  )
{
  STATIC CONST CHAR8 *CONST  KnownTags[] = {
    "function_calls",
    "calls",
    "invoke",
    "parameter"
  };
  CONST CHAR8                *Cur;
  CONST CHAR8                *AttrPtr = NULL;
  BOOLEAN                    IsClose  = FALSE;
  UINTN                      DelimCnt = 0;
  UINTN                      Idx;
  BOOLEAN                    Matched  = FALSE;
  CHAR8                      Quote    = '\0';

  if ((P == NULL) || (P[0] != '<')) {
    return FALSE;
  }

  Cur = P + 1;
  if (*Cur == '/') {
    IsClose = TRUE;
    Cur++;
  }

  Cur = SkipDsmlDelims (Cur, &DelimCnt);
  if ((DelimCnt == 0) || (AgentAsciiStrniCmp (Cur, "DSML", 4) != 0)) {
    return FALSE;
  }

  Cur = SkipDsmlDelims (Cur + 4, &DelimCnt);
  if (DelimCnt == 0) {
    return FALSE;
  }

  if (ExpectedTag != NULL) {
    UINTN  TagLen = AsciiStrLen (ExpectedTag);
    if ((AgentAsciiStrniCmp (Cur, ExpectedTag, TagLen) == 0) && IsDsmlTagBoundary (Cur[TagLen])) {
      AttrPtr = Cur + TagLen;
      Matched = TRUE;
    }
  } else {
    for (Idx = 0; Idx < ARRAY_SIZE (KnownTags); Idx++) {
      UINTN  TagLen = AsciiStrLen (KnownTags[Idx]);
      if ((AgentAsciiStrniCmp (Cur, KnownTags[Idx], TagLen) == 0) && IsDsmlTagBoundary (Cur[TagLen])) {
        AttrPtr = Cur + TagLen;
        Matched = TRUE;
        break;
      }
    }
  }

  if (!Matched) {
    return FALSE;
  }

  Cur = AttrPtr;
  while (*Cur != '\0') {
    if (Quote != '\0') {
      if (*Cur == Quote) {
        Quote = '\0';
      }
    } else {
      if ((*Cur == '"') || (*Cur == '\'')) {
        Quote = *Cur;
      } else if (*Cur == '>') {
        if (OutIsClose != NULL) {
          *OutIsClose = IsClose;
        }

        if (OutAttrStart != NULL) {
          *OutAttrStart = AttrPtr;
        }

        if (OutAfterGt != NULL) {
          *OutAfterGt = Cur + 1;
        }

        return TRUE;
      }
    }

    Cur++;
  }

  return FALSE;
}

STATIC
BOOLEAN
ExtractDsmlAttr (
  IN  CONST CHAR8   *AttrStart,
  IN  CONST CHAR8   *TagCloseGt,
  IN  CONST CHAR8   *AttrName,
  OUT AGENT_STRBUF  *OutVal
  )
{
  UINTN        NameLen;
  CONST CHAR8  *P;
  CONST CHAR8  *End;

  if ((AttrStart == NULL) || (TagCloseGt == NULL) || (AttrName == NULL) || (OutVal == NULL)) {
    return FALSE;
  }

  AgentStrBufClear (OutVal);
  NameLen = AsciiStrLen (AttrName);
  P       = AttrStart;
  End     = TagCloseGt;

  while (P < End) {
    if (((P == AttrStart) || (P[-1] == ' ') || (P[-1] == '\t') || (P[-1] == '\r') || (P[-1] == '\n')) &&
        ((UINTN)(End - P) > NameLen) &&
        (AgentAsciiStrniCmp (P, AttrName, NameLen) == 0))
    {
      CONST CHAR8  *Q = P + NameLen;
      while ((Q < End) && ((*Q == ' ') || (*Q == '\t'))) {
        Q++;
      }

      if ((Q < End) && (*Q == '=')) {
        Q++;
        while ((Q < End) && ((*Q == ' ') || (*Q == '\t'))) {
          Q++;
        }

        if ((Q < End) && ((*Q == '"') || (*Q == '\''))) {
          CHAR8  QuoteChar = *Q++;
          while ((Q < End) && (*Q != QuoteChar)) {
            AgentStrBufAppendChar (OutVal, *Q++);
          }

          return TRUE;
        }
      }
    }

    P++;
  }

  return FALSE;
}

STATIC
VOID
ParseDsmlInvokeParameters (
  IN  CONST CHAR8   *BodyStart,
  IN  CONST CHAR8   *BodyEnd,
  OUT AGENT_STRBUF  *OutArgsJson
  )
{
  CONST CHAR8   *Cur = BodyStart;
  AGENT_STRBUF  ParamName;
  AGENT_STRBUF  StringAttr;
  UINTN         ParamCount = 0;

  AgentStrBufClear (OutArgsJson);
  AgentStrBufAppendChar (OutArgsJson, '{');

  if (EFI_ERROR (AgentStrBufInit (&ParamName, 64))) {
    AgentStrBufAppendChar (OutArgsJson, '}');
    return;
  }

  if (EFI_ERROR (AgentStrBufInit (&StringAttr, 16))) {
    AgentStrBufFree (&ParamName);
    AgentStrBufAppendChar (OutArgsJson, '}');
    return;
  }

  while (Cur < BodyEnd) {
    BOOLEAN      IsClose    = FALSE;
    CONST CHAR8  *AttrStart = NULL;
    CONST CHAR8  *AfterGt   = NULL;

    if ((*Cur == '<') && MatchDsmlTag (Cur, "parameter", &IsClose, &AttrStart, &AfterGt) && !IsClose && (AfterGt <= BodyEnd)) {
      CONST CHAR8  *Scan   = AfterGt;
      CONST CHAR8  *ValEnd = BodyEnd;
      CONST CHAR8  *NextCur = BodyEnd;
      BOOLEAN      IsStringParam = TRUE;

      ExtractDsmlAttr (AttrStart, AfterGt - 1, "name", &ParamName);
      if (ExtractDsmlAttr (AttrStart, AfterGt - 1, "string", &StringAttr) &&
          (AgentAsciiStriCmp (StringAttr.Data, "false") == 0))
      {
        IsStringParam = FALSE;
      }

      while (Scan < BodyEnd) {
        BOOLEAN      CloseP  = FALSE;
        CONST CHAR8  *CloseGt = NULL;
        if ((*Scan == '<') && MatchDsmlTag (Scan, "parameter", &CloseP, NULL, &CloseGt) && CloseP && (CloseGt <= BodyEnd)) {
          ValEnd  = Scan;
          NextCur = CloseGt;
          break;
        }

        if ((*Scan == '<') && MatchDsmlTag (Scan, NULL, &CloseP, NULL, NULL) && !CloseP && (Scan > AfterGt)) {
          ValEnd  = Scan;
          NextCur = Scan;
          break;
        }

        Scan++;
      }

      if (ParamName.Length > 0) {
        UINTN  ValLen   = (UINTN)(ValEnd - AfterGt);
        CHAR8  *ValCopy = AllocateZeroPool (ValLen + 1);
        if (ValCopy != NULL) {
          if (ValLen > 0) {
            CopyMem (ValCopy, AfterGt, ValLen);
          }

          ValCopy[ValLen] = '\0';
          if (ParamCount > 0) {
            AgentStrBufAppendChar (OutArgsJson, ',');
          }

          JsonEscapeAppend (OutArgsJson, ParamName.Data);
          AgentStrBufAppendChar (OutArgsJson, ':');

          if (!IsStringParam) {
            CHAR8       *Trimmed = AgentTrimAscii (ValCopy);
            JSON_VALUE  *Parsed  = NULL;
            if ((*Trimmed != '\0') && !EFI_ERROR (JsonParse (Trimmed, AsciiStrLen (Trimmed), &Parsed)) && (Parsed != NULL)) {
              AgentStrBufAppend (OutArgsJson, Trimmed);
              JsonFree (Parsed);
            } else {
              JsonEscapeAppend (OutArgsJson, ValCopy);
            }
          } else {
            JsonEscapeAppend (OutArgsJson, ValCopy);
          }

          FreePool (ValCopy);
          ParamCount++;
        }
      }

      Cur = NextCur;
      continue;
    }

    Cur++;
  }

  AgentStrBufFree (&StringAttr);
  AgentStrBufFree (&ParamName);
  AgentStrBufAppendChar (OutArgsJson, '}');
}

STATIC
BOOLEAN
HasDsmlCallMarkup (
  IN CONST CHAR8  *Text
  )
{
  CONST CHAR8  *P;

  if (Text == NULL) {
    return FALSE;
  }

  for (P = Text; *P != '\0'; P++) {
    if (*P == '<') {
      if (MatchDsmlTag (P, "calls", NULL, NULL, NULL) ||
          MatchDsmlTag (P, "function_calls", NULL, NULL, NULL) ||
          MatchDsmlTag (P, "invoke", NULL, NULL, NULL))
      {
        return TRUE;
      }
    }
  }

  return FALSE;
}

STATIC
CONST CHAR8 *
FindMatchingCloseTagEnd (
  IN CONST CHAR8  *StartAfterOpen,
  IN CONST CHAR8  *TagName
  )
{
  CONST CHAR8  *P = StartAfterOpen;

  while (*P != '\0') {
    BOOLEAN      IsClose = FALSE;
    CONST CHAR8  *AfterGt = NULL;
    if ((*P == '<') && MatchDsmlTag (P, TagName, &IsClose, NULL, &AfterGt) && IsClose) {
      return AfterGt;
    }

    P++;
  }

  return P;
}

STATIC
VOID
ProcessDsmlFallback (
  IN     BOOLEAN          AllowTools,
  IN OUT LLM_CHAT_RESULT  *Result
  )
{
  CONST CHAR8    *Text;
  CONST CHAR8    *P;
  LLM_TOOL_CALL  *ParsedCalls = NULL;
  UINTN          CallCount    = 0;
  AGENT_STRBUF   InvokeName;
  AGENT_STRBUF   ArgsJson;
  AGENT_STRBUF   Cleaned;
  CHAR8          IdBuf[32];

  if ((Result == NULL) || (Result->AssistantText == NULL) || (*Result->AssistantText == '\0')) {
    return;
  }

  Text = Result->AssistantText;
  if (!HasDsmlCallMarkup (Text)) {
    return;
  }

  if (AllowTools && (Result->ToolCallCount == 0) &&
      !EFI_ERROR (AgentStrBufInit (&InvokeName, 64)) &&
      !EFI_ERROR (AgentStrBufInit (&ArgsJson, 128)))
  {
    ParsedCalls = AllocateZeroPool (32 * sizeof (LLM_TOOL_CALL));
    if (ParsedCalls != NULL) {
      P = Text;
      while ((*P != '\0') && (CallCount < 32)) {
        BOOLEAN      IsClose    = FALSE;
        CONST CHAR8  *AttrStart = NULL;
        CONST CHAR8  *AfterGt   = NULL;

        if ((*P == '<') && MatchDsmlTag (P, "invoke", &IsClose, &AttrStart, &AfterGt) && !IsClose) {
          CONST CHAR8  *Scan    = AfterGt;
          CONST CHAR8  *BodyEnd = NULL;
          CONST CHAR8  *NextP   = NULL;

          ExtractDsmlAttr (AttrStart, AfterGt - 1, "name", &InvokeName);
          while (*Scan != '\0') {
            BOOLEAN      CloseFlag = FALSE;
            CONST CHAR8  *CloseGt   = NULL;
            if (*Scan == '<') {
              if (MatchDsmlTag (Scan, "invoke", &CloseFlag, NULL, &CloseGt)) {
                BodyEnd = Scan;
                NextP   = CloseFlag ? CloseGt : Scan;
                break;
              }

              if ((MatchDsmlTag (Scan, "calls", &CloseFlag, NULL, &CloseGt) ||
                   MatchDsmlTag (Scan, "function_calls", &CloseFlag, NULL, &CloseGt)) &&
                  CloseFlag)
              {
                BodyEnd = Scan;
                NextP   = CloseGt;
                break;
              }
            }

            Scan++;
          }

          if (BodyEnd == NULL) {
            BodyEnd = Scan;
            NextP   = Scan;
          }

          if (InvokeName.Length > 0) {
            ParseDsmlInvokeParameters (AfterGt, BodyEnd, &ArgsJson);
            AsciiSPrint (IdBuf, sizeof (IdBuf), "call_dsml_%u", (UINT32)CallCount);
            ParsedCalls[CallCount].Id            = AgentAsciiStrDup (IdBuf);
            ParsedCalls[CallCount].Name          = AgentAsciiStrDup (InvokeName.Data);
            ParsedCalls[CallCount].ArgumentsJson = AgentAsciiStrDup (ArgsJson.Data);
            CallCount++;
          }

          P = NextP;
          continue;
        }

        P++;
      }

      if (CallCount > 0) {
        Result->ToolCalls     = ParsedCalls;
        Result->ToolCallCount = CallCount;
      } else {
        FreePool (ParsedCalls);
      }
    }

    AgentStrBufFree (&ArgsJson);
    AgentStrBufFree (&InvokeName);
  }

  // Strip all DSML blocks and unclosed trailing DSML fragments from AssistantText.
  if (!EFI_ERROR (AgentStrBufInit (&Cleaned, AsciiStrLen (Text) + 16))) {
    P = Text;
    while (*P != '\0') {
      if (*P == '<') {
        BOOLEAN      IsClose = FALSE;
        CONST CHAR8  *AfterGt = NULL;

        if (MatchDsmlTag (P, "calls", &IsClose, NULL, &AfterGt)) {
          P = IsClose ? AfterGt : FindMatchingCloseTagEnd (AfterGt, "calls");
          continue;
        }

        if (MatchDsmlTag (P, "function_calls", &IsClose, NULL, &AfterGt)) {
          P = IsClose ? AfterGt : FindMatchingCloseTagEnd (AfterGt, "function_calls");
          continue;
        }

        if (MatchDsmlTag (P, "invoke", &IsClose, NULL, &AfterGt)) {
          P = IsClose ? AfterGt : FindMatchingCloseTagEnd (AfterGt, "invoke");
          continue;
        }

        if (MatchDsmlTag (P, NULL, NULL, NULL, &AfterGt)) {
          P = AfterGt;
          continue;
        }

        if (MatchDsmlPrefixOnly (P)) {
          break;
        }
      }

      AgentStrBufAppendChar (&Cleaned, *P++);
    }

    if (Cleaned.Data != NULL) {
      CHAR8  *Trimmed = AgentTrimAscii (Cleaned.Data);
      FreePool (Result->AssistantText);
      Result->AssistantText = (*Trimmed != '\0') ? AgentAsciiStrDup (Trimmed) : NULL;
    }

    AgentStrBufFree (&Cleaned);
  }
}

STATIC
CONST CHAR8 *
RoleToString (
  IN LLM_ROLE  Role
  )
{
  switch (Role) {
    case LLM_ROLE_SYSTEM:    return "system";
    case LLM_ROLE_USER:      return "user";
    case LLM_ROLE_ASSISTANT: return "assistant";
    case LLM_ROLE_TOOL:      return "tool";
    default:                 return "user";
  }
}

STATIC
EFI_STATUS
BuildChatRequestJson (
  IN  CONST AGENT_CONFIG  *Config,
  IN  CONST LLM_MESSAGE   *History,
  IN  UINTN               HistoryCount,
  IN  BOOLEAN             AllowTools,
  IN  BOOLEAN             UseStream,
  OUT AGENT_STRBUF        *OutBody
  )
{
  EFI_STATUS  Status;
  UINTN       Idx;
  UINTN       TcIdx;

  Status = AgentStrBufInit (OutBody, 8192);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  AgentStrBufAppend (OutBody, "{\"model\":");
  JsonEscapeAppend (OutBody, Config->Model);
  AgentStrBufAppend (OutBody, ",\"temperature\":0.2");
  if (Config->MaxTokens > 0U) {
    AgentStrBufAppendFmt (OutBody, ",\"max_tokens\":%u", Config->MaxTokens);
  }

  {
    CONST CHAR8  *EffortVal = AgentReasoningEffortApiValue (Config->ReasoningEffort);
    if (EffortVal != NULL) {
      AgentStrBufAppendFmt (OutBody, ",\"reasoning_effort\":\"%a\"", EffortVal);
    }
  }

  AgentStrBufAppendFmt (OutBody, "%a,\"messages\":[", UseStream ? ",\"stream\":true" : "");

  for (Idx = 0; Idx < HistoryCount; Idx++) {
    CONST LLM_MESSAGE  *M = &History[Idx];
    if (Idx > 0) {
      AgentStrBufAppendChar (OutBody, ',');
    }

    AgentStrBufAppend (OutBody, "{\"role\":");
    JsonEscapeAppend (OutBody, RoleToString (M->Role));

    if ((M->Role == LLM_ROLE_ASSISTANT) && (M->ToolCallCount > 0)) {
      if ((M->Content != NULL) && (M->Content[0] != '\0')) {
        AgentStrBufAppend (OutBody, ",\"content\":");
        JsonEscapeAppend (OutBody, M->Content);
      } else {
        AgentStrBufAppend (OutBody, ",\"content\":null");
      }

      AgentStrBufAppend (OutBody, ",\"tool_calls\":[");
      for (TcIdx = 0; TcIdx < M->ToolCallCount; TcIdx++) {
        if (TcIdx > 0) {
          AgentStrBufAppendChar (OutBody, ',');
        }

        AgentStrBufAppend (OutBody, "{\"id\":");
        JsonEscapeAppend (OutBody, (M->ToolCalls[TcIdx].Id != NULL) ? M->ToolCalls[TcIdx].Id : "call_0");
        AgentStrBufAppend (OutBody, ",\"type\":\"function\",\"function\":{\"name\":");
        JsonEscapeAppend (OutBody, (M->ToolCalls[TcIdx].Name != NULL) ? M->ToolCalls[TcIdx].Name : "");
        AgentStrBufAppend (OutBody, ",\"arguments\":");
        JsonEscapeAppend (OutBody, (M->ToolCalls[TcIdx].ArgumentsJson != NULL) ? M->ToolCalls[TcIdx].ArgumentsJson : "{}");
        AgentStrBufAppend (OutBody, "}}");
      }

      AgentStrBufAppendChar (OutBody, ']');
    } else if (M->Role == LLM_ROLE_TOOL) {
      AgentStrBufAppend (OutBody, ",\"tool_call_id\":");
      JsonEscapeAppend (OutBody, (M->ToolCallId != NULL) ? M->ToolCallId : "call_0");
      if ((M->ToolName != NULL) && (M->ToolName[0] != '\0')) {
        AgentStrBufAppend (OutBody, ",\"name\":");
        JsonEscapeAppend (OutBody, M->ToolName);
      }

      AgentStrBufAppend (OutBody, ",\"content\":");
      JsonEscapeAppend (OutBody, (M->Content != NULL) ? M->Content : "");
    } else {
      AgentStrBufAppend (OutBody, ",\"content\":");
      JsonEscapeAppend (OutBody, (M->Content != NULL) ? M->Content : "");
    }

    AgentStrBufAppendChar (OutBody, '}');
  }

  AgentStrBufAppendChar (OutBody, ']');
  if (AllowTools) {
    AgentStrBufAppend (OutBody, ",\"tools\":");
    Status = AgentToolsBuildOpenAiSchema (OutBody);
    if (EFI_ERROR (Status)) {
      AgentStrBufFree (OutBody);
      return Status;
    }

    AgentStrBufAppend (OutBody, ",\"tool_choice\":\"auto\"");
  }

  AgentStrBufAppendChar (OutBody, '}');
  return EFI_SUCCESS;
}

EFI_STATUS
AgentLlmChat (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST LLM_MESSAGE      *History,
  IN  UINTN                  HistoryCount,
  IN  AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN  VOID                   *CbContext OPTIONAL,
  OUT LLM_CHAT_RESULT        *Result
  )
{
  return AgentLlmChatEx (
           Config,
           History,
           HistoryCount,
           StageCb,
           CancelCb,
           CbContext,
           TRUE,
           Result
           );
}

#define SSE_MAX_TOOL_CALLS  32U

typedef struct {
  BOOLEAN       Used;
  AGENT_STRBUF  Id;
  AGENT_STRBUF  Name;
  AGENT_STRBUF  Args;
} SSE_TC_ACCUM;

typedef struct {
  AGENT_STRBUF        LineBuf;
  AGENT_STRBUF        ContentBuf;
  AGENT_STRBUF        ReasoningBuf;
  SSE_TC_ACCUM        Tc[SSE_MAX_TOOL_CALLS];
  BOOLEAN             SawSseData;
  BOOLEAN             Done;
  BOOLEAN             RepetitionAborted;
  CHAR8               FinishReason[32];
  UINTN               LastCheckContentLen;
  UINTN               LastCheckReasonLen;
  INT64               TotalTokens;
  AGENT_LLM_DELTA_CB  DeltaCb;
  VOID                *DeltaCtx;
} SSE_ACCUM;

STATIC
UINTN
CountDistinctBytes (
  IN CONST CHAR8  *Data,
  IN UINTN        Len
  )
{
  UINT8  Seen[32];
  UINTN  Idx;
  UINTN  Count = 0;

  ZeroMem (Seen, sizeof (Seen));
  for (Idx = 0; Idx < Len; Idx++) {
    UINT8  B    = (UINT8)Data[Idx];
    UINT8  Mask = (UINT8)(1U << (B & 7U));
    if ((Seen[B >> 3] & Mask) == 0U) {
      Seen[B >> 3] |= Mask;
      Count++;
    }
  }

  return Count;
}

STATIC
BOOLEAN
DetectStreamRepetition (
  IN  CONST CHAR8  *Buf,
  IN  UINTN        Len,
  OUT UINTN        *OutTruncLen
  )
{
  UINTN        NeedleLen;
  CONST CHAR8  *Tail;
  UINTN        SearchStart;
  UINTN        SearchEnd;
  UINTN        Pos;
  UINTN        Period;

  if ((Buf == NULL) || (Len < 360U)) {
    return FALSE;
  }

  // Tier A: trailing 180-byte block matches back-to-back OR appears >= 2 prior times
  // within [180..3072] bytes back (avoids false positives on repeated markdown tables).
  NeedleLen = 180U;
  Tail      = Buf + Len - NeedleLen;
  if (CountDistinctBytes (Tail, NeedleLen) >= 14U) {
    if ((Len >= 2U * NeedleLen) && (CompareMem (Buf + Len - (2U * NeedleLen), Tail, NeedleLen) == 0)) {
      if (OutTruncLen != NULL) {
        *OutTruncLen = AgentUtf8SafeTruncLen (Buf, Len - NeedleLen);
      }

      return TRUE;
    }

    UINTN  PriorMatches = 0;
    SearchEnd   = Len - (2U * NeedleLen);
    SearchStart = (Len > (NeedleLen + 3072U)) ? (Len - NeedleLen - 3072U) : 0U;
    for (Pos = SearchEnd + 1U; Pos > SearchStart; ) {
      Pos--;
      if ((Buf[Pos] == Tail[0]) && (CompareMem (Buf + Pos, Tail, NeedleLen) == 0)) {
        PriorMatches++;
        if (PriorMatches >= 2U) {
          if (OutTruncLen != NULL) {
            *OutTruncLen = AgentUtf8SafeTruncLen (Buf, Len - NeedleLen);
          }

          return TRUE;
        }
      }
    }
  }

  // Tier B: trailing phrase of length 48..179 repeated 3 times consecutively.
  for (Period = 48U; Period < 180U; Period++) {
    if (Len < (3U * Period)) {
      break;
    }

    if ((CompareMem (Buf + Len - Period, Buf + Len - (2U * Period), Period) == 0) &&
        (CompareMem (Buf + Len - Period, Buf + Len - (3U * Period), Period) == 0) &&
        (CountDistinctBytes (Buf + Len - Period, Period) >= 10U))
    {
      if (OutTruncLen != NULL) {
        *OutTruncLen = AgentUtf8SafeTruncLen (Buf, Len - (2U * Period));
      }

      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
SseAccumFree (
  IN OUT SSE_ACCUM  *Acc
  )
{
  UINTN  Idx;

  AgentStrBufFree (&Acc->LineBuf);
  AgentStrBufFree (&Acc->ContentBuf);
  AgentStrBufFree (&Acc->ReasoningBuf);
  for (Idx = 0; Idx < SSE_MAX_TOOL_CALLS; Idx++) {
    AgentStrBufFree (&Acc->Tc[Idx].Id);
    AgentStrBufFree (&Acc->Tc[Idx].Name);
    AgentStrBufFree (&Acc->Tc[Idx].Args);
  }
}

STATIC
VOID
AppendNoticeToString (
  IN OUT CHAR8        **TargetStr,
  IN     CONST CHAR8  *Notice
  )
{
  AGENT_STRBUF  Buf;

  if ((TargetStr == NULL) || (Notice == NULL) || (*Notice == '\0')) {
    return;
  }

  if (EFI_ERROR (AgentStrBufInit (&Buf, 256))) {
    return;
  }

  if ((*TargetStr != NULL) && (**TargetStr != '\0')) {
    AgentStrBufAppend (&Buf, *TargetStr);
    FreePool (*TargetStr);
  } else if (*TargetStr != NULL) {
    FreePool (*TargetStr);
  }

  AgentStrBufAppend (&Buf, Notice);
  *TargetStr = Buf.Data;
}

STATIC
VOID
ProcessSseLine (
  IN OUT SSE_ACCUM  *Acc,
  IN     CHAR8      *Line
  )
{
  CHAR8       *Trim;
  JSON_VALUE  *Root;
  CONST JSON_VALUE  *UsageObj;
  CONST JSON_VALUE  *Choices;
  CONST JSON_VALUE  *Choice0;
  CONST JSON_VALUE  *Delta;
  CONST CHAR8       *RStr;
  CONST CHAR8       *CStr;
  CONST JSON_VALUE  *TcArr;
  UINTN             TcLen;
  UINTN             Idx;

  Trim = AgentTrimAscii (Line);
  if ((Trim == NULL) || (*Trim == '\0') || (*Trim == ':')) {
    return;
  }

  if (AgentAsciiStrniCmp (Trim, "data:", 5) != 0) {
    return;
  }

  Trim += 5;
  while ((*Trim == ' ') || (*Trim == '\t')) {
    Trim++;
  }

  Acc->SawSseData = TRUE;
  if (AgentAsciiStriCmp (Trim, "[DONE]") == 0) {
    Acc->Done = TRUE;
    return;
  }

  Root = NULL;
  if (EFI_ERROR (JsonParse (Trim, AsciiStrLen (Trim), &Root)) || (Root == NULL)) {
    return;
  }

  UsageObj = JsonGetObjectField (Root, "usage");
  if (UsageObj != NULL) {
    INT64  Tok = 0;
    if (JsonGetInt (JsonGetObjectField (UsageObj, "total_tokens"), &Tok) && (Tok > 0)) {
      Acc->TotalTokens = Tok;
    }
  }

  Choices = JsonGetObjectField (Root, "choices");
  Choice0 = JsonArrayGet (Choices, 0);
  {
    CONST CHAR8  *FinishStr = JsonGetString (JsonGetObjectField (Choice0, "finish_reason"));
    if ((FinishStr != NULL) && (FinishStr[0] != '\0')) {
      UINTN  FLen = AsciiStrLen (FinishStr);
      if (FLen >= sizeof (Acc->FinishReason)) {
        FLen = sizeof (Acc->FinishReason) - 1;
      }

      CopyMem (Acc->FinishReason, FinishStr, FLen);
      Acc->FinishReason[FLen] = '\0';
    }
  }
  if (Acc->RepetitionAborted) {
    JsonFree (Root);
    return;
  }

  Delta   = JsonGetObjectField (Choice0, "delta");
  if (Delta != NULL) {
    RStr = JsonGetString (JsonGetObjectField (Delta, "reasoning_content"));
    if (RStr == NULL) {
      RStr = JsonGetString (JsonGetObjectField (Delta, "reasoning"));
    }

    if ((RStr != NULL) && (*RStr != '\0')) {
      AgentStrBufAppend (&Acc->ReasoningBuf, RStr);
      if ((Acc->ReasoningBuf.Data != NULL) &&
          (Acc->ReasoningBuf.Length >= Acc->LastCheckReasonLen + 64U))
      {
        UINTN  TruncLen = 0;
        Acc->LastCheckReasonLen = Acc->ReasoningBuf.Length;
        if (DetectStreamRepetition (Acc->ReasoningBuf.Data, Acc->ReasoningBuf.Length, &TruncLen)) {
          Acc->ReasoningBuf.Length           = TruncLen;
          Acc->ReasoningBuf.Data[TruncLen]   = '\0';
          AgentStrBufAppend (&Acc->ReasoningBuf, "\n\n[Repetition guard: stopped repetitive reasoning]");
          if (Acc->DeltaCb != NULL) {
            Acc->DeltaCb (TRUE, Acc->ReasoningBuf.Data, Acc->DeltaCtx);
          }

          Acc->RepetitionAborted = TRUE;
          Acc->Done              = TRUE;
          JsonFree (Root);
          return;
        }
      }

      if (Acc->DeltaCb != NULL) {
        Acc->DeltaCb (TRUE, Acc->ReasoningBuf.Data, Acc->DeltaCtx);
      }
    }

    CStr = JsonGetString (JsonGetObjectField (Delta, "content"));
    if ((CStr != NULL) && (*CStr != '\0')) {
      AgentStrBufAppend (&Acc->ContentBuf, CStr);
      if ((Acc->ContentBuf.Data != NULL) &&
          (Acc->ContentBuf.Length >= Acc->LastCheckContentLen + 64U))
      {
        UINTN  TruncLen = 0;
        Acc->LastCheckContentLen = Acc->ContentBuf.Length;
        if (DetectStreamRepetition (Acc->ContentBuf.Data, Acc->ContentBuf.Length, &TruncLen)) {
          Acc->ContentBuf.Length           = TruncLen;
          Acc->ContentBuf.Data[TruncLen]   = '\0';
          AgentStrBufAppend (&Acc->ContentBuf, "\n\n[Repetition guard: stopped repetitive output]");
          if (Acc->DeltaCb != NULL) {
            Acc->DeltaCb (FALSE, Acc->ContentBuf.Data, Acc->DeltaCtx);
          }

          Acc->RepetitionAborted = TRUE;
          Acc->Done              = TRUE;
          JsonFree (Root);
          return;
        }
      }

      if (Acc->DeltaCb != NULL) {
        Acc->DeltaCb (FALSE, Acc->ContentBuf.Data, Acc->DeltaCtx);
      }
    }

    TcArr = JsonGetObjectField (Delta, "tool_calls");
    TcLen = JsonArrayLen (TcArr);
    for (Idx = 0; Idx < TcLen; Idx++) {
      CONST JSON_VALUE  *TcObj = JsonArrayGet (TcArr, Idx);
      CONST JSON_VALUE  *FnObj = JsonGetObjectField (TcObj, "function");
      INT64             SlotIdx = (INT64)Idx;
      CONST CHAR8       *IdStr;
      CONST CHAR8       *NameStr;
      CONST CHAR8       *ArgsStr;

      JsonGetInt (JsonGetObjectField (TcObj, "index"), &SlotIdx);
      if ((SlotIdx < 0) || ((UINTN)SlotIdx >= SSE_MAX_TOOL_CALLS)) {
        continue;
      }

      if (!Acc->Tc[SlotIdx].Used) {
        Acc->Tc[SlotIdx].Used = TRUE;
        AgentStrBufInit (&Acc->Tc[SlotIdx].Id, 32);
        AgentStrBufInit (&Acc->Tc[SlotIdx].Name, 32);
        AgentStrBufInit (&Acc->Tc[SlotIdx].Args, 128);
      }

      IdStr = JsonGetString (JsonGetObjectField (TcObj, "id"));
      if ((IdStr != NULL) && (*IdStr != '\0')) {
        AgentStrBufAppend (&Acc->Tc[SlotIdx].Id, IdStr);
      }

      NameStr = JsonGetString (JsonGetObjectField (FnObj, "name"));
      if ((NameStr != NULL) && (*NameStr != '\0')) {
        AgentStrBufAppend (&Acc->Tc[SlotIdx].Name, NameStr);
      }

      ArgsStr = JsonGetString (JsonGetObjectField (FnObj, "arguments"));
      if ((ArgsStr != NULL) && (*ArgsStr != '\0')) {
        AgentStrBufAppend (&Acc->Tc[SlotIdx].Args, ArgsStr);
      }
    }
  }

  JsonFree (Root);
}

STATIC
EFI_STATUS
EFIAPI
OnSseHttpChunk (
  IN CONST CHAR8  *Chunk,
  IN UINTN        ChunkLen,
  IN VOID         *Context
  )
{
  SSE_ACCUM  *Acc = (SSE_ACCUM *)Context;
  UINTN      Pos;

  if ((Acc == NULL) || (Chunk == NULL) || (ChunkLen == 0)) {
    return EFI_SUCCESS;
  }

  if (Acc->RepetitionAborted) {
    return EFI_ABORTED;
  }

  for (Pos = 0; Pos < ChunkLen; Pos++) {
    CHAR8  Ch = Chunk[Pos];
    if (Ch == '\n') {
      if (Acc->LineBuf.Data != NULL) {
        ProcessSseLine (Acc, Acc->LineBuf.Data);
      }

      AgentStrBufClear (&Acc->LineBuf);
      if (Acc->RepetitionAborted) {
        return EFI_ABORTED;
      }

      if (Acc->Done) {
        return EFI_END_OF_FILE;
      }
    } else if (Ch != '\r') {
      if (Acc->LineBuf.Length < 65536U) {
        AgentStrBufAppendChar (&Acc->LineBuf, Ch);
      }
    }
  }

  if (Acc->RepetitionAborted) {
    return EFI_ABORTED;
  }

  return Acc->Done ? EFI_END_OF_FILE : EFI_SUCCESS;
}

EFI_STATUS
AgentLlmChatEx (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST LLM_MESSAGE      *History,
  IN  UINTN                  HistoryCount,
  IN  AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN  VOID                   *CbContext OPTIONAL,
  IN  BOOLEAN                AllowTools,
  OUT LLM_CHAT_RESULT        *Result
  )
{
  return AgentLlmChatStream (
           Config,
           History,
           HistoryCount,
           StageCb,
           CancelCb,
           CbContext,
           NULL,
           NULL,
           AllowTools,
           Result
           );
}

EFI_STATUS
AgentLlmChatStream (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST LLM_MESSAGE      *History,
  IN  UINTN                  HistoryCount,
  IN  AGENT_HTTP_STAGE_CB    StageCb      OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb     OPTIONAL,
  IN  VOID                   *CbContext   OPTIONAL,
  IN  AGENT_LLM_DELTA_CB     DeltaCb      OPTIONAL,
  IN  VOID                   *DeltaContext OPTIONAL,
  IN  BOOLEAN                AllowTools,
  OUT LLM_CHAT_RESULT        *Result
  )
{
  EFI_STATUS           Status;
  AGENT_STRBUF         ReqJson;
  AGENT_HTTP_RESPONSE  HttpRsp;
  SSE_ACCUM            *Sse = NULL;
  BOOLEAN              UseStream;
  BOOLEAN              FallbackDone = FALSE;
  JSON_VALUE           *Root;
  CONST JSON_VALUE     *ErrObj;
  CONST CHAR8          *ErrMsg;
  CONST JSON_VALUE     *Choices;
  CONST JSON_VALUE     *Choice0;
  CONST JSON_VALUE     *MsgObj;
  CONST CHAR8          *ContentStr;
  CONST CHAR8          *ReasonStr;
  CONST JSON_VALUE     *ToolCallsArr;
  CONST JSON_VALUE     *UsageObj;
  UINTN                TcCount;
  UINTN                Idx;

  if ((Config == NULL) || (History == NULL) || (Result == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Result, sizeof (LLM_CHAT_RESULT));
  ZeroMem (&ReqJson, sizeof (ReqJson));
  ZeroMem (&HttpRsp, sizeof (HttpRsp));
  Root      = NULL;
  UseStream = (DeltaCb != NULL) && Config->StreamEnabled;

RetryRequest:
  Status = BuildChatRequestJson (Config, History, HistoryCount, AllowTools, UseStream, &ReqJson);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (Result->ErrorMessage, sizeof (Result->ErrorMessage), "Failed to serialize request JSON: %r", Status);
    return Status;
  }

  if (UseStream) {
    Sse = AllocateZeroPool (sizeof (*Sse));
    if (Sse != NULL) {
      AgentStrBufInit (&Sse->LineBuf, 512);
      AgentStrBufInit (&Sse->ContentBuf, 1024);
      AgentStrBufInit (&Sse->ReasoningBuf, 512);
      Sse->DeltaCb  = DeltaCb;
      Sse->DeltaCtx = DeltaContext;
    } else {
      UseStream = FALSE;
    }
  }

  Status = AgentHttpPostJsonStream (
             Config,
             Config->ApiUrl,
             Config->ApiKey,
             ReqJson.Data,
             ReqJson.Length,
             StageCb,
             CancelCb,
             CbContext,
             UseStream ? OnSseHttpChunk : NULL,
             UseStream ? Sse : NULL,
             &HttpRsp
             );
  AgentStrBufFree (&ReqJson);

  Result->HttpStatus = HttpRsp.StatusCode;
  if ((Sse != NULL) && Sse->RepetitionAborted) {
    Result->TotalTokens = Sse->TotalTokens;
    if (Sse->ContentBuf.Length > 0) {
      Result->AssistantText = AgentAsciiStrDup (Sse->ContentBuf.Data);
    } else {
      Result->AssistantText = AgentAsciiStrDup ("[Repetition guard: stopped repetitive model output]");
    }

    if (Sse->ReasoningBuf.Length > 0) {
      Result->ReasoningText = AgentAsciiStrDup (Sse->ReasoningBuf.Data);
    }

    Result->Success = TRUE;
    SseAccumFree (Sse);
    FreePool (Sse);
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_SUCCESS;
  }

  if ((Sse != NULL) && (Sse->LineBuf.Length > 0) && (Sse->LineBuf.Data != NULL)) {
    ProcessSseLine (Sse, Sse->LineBuf.Data);
    AgentStrBufClear (&Sse->LineBuf);
  }

  {
    BOOLEAN  UserCancelled  = (CancelCb != NULL) && CancelCb (CbContext);
    BOOLEAN  StreamComplete = (Sse != NULL) && (Sse->Done || (Sse->FinishReason[0] != '\0'));
    BOOLEAN  ShouldFallback = UseStream &&
                              !FallbackDone &&
                              (Sse != NULL) &&
                              !Sse->RepetitionAborted &&
                              !UserCancelled &&
                              (Sse->ContentBuf.Length < 128U) &&
                              ((EFI_ERROR (Status) && (Status != EFI_ABORTED)) ||
                               (Sse->SawSseData && !StreamComplete));

    if (ShouldFallback) {
      FallbackDone = TRUE;
      if (StageCb != NULL) {
        StageCb ("Stream interrupted; retrying non-streaming...", CbContext);
      }

      SseAccumFree (Sse);
      FreePool (Sse);
      Sse = NULL;
      AgentHttpFreeResponse (&HttpRsp);
      ZeroMem (&HttpRsp, sizeof (HttpRsp));
      ZeroMem (&ReqJson, sizeof (ReqJson));
      UseStream = FALSE;
      goto RetryRequest;
    }
  }

  if (EFI_ERROR (Status)) {
    if ((Sse != NULL) && (Sse->ContentBuf.Length > 0)) {
      Result->AssistantText = AgentAsciiStrDup (Sse->ContentBuf.Data);
    }

    if ((Sse != NULL) && (Sse->ReasoningBuf.Length > 0)) {
      Result->ReasoningText = AgentAsciiStrDup (Sse->ReasoningBuf.Data);
    }

    if (Sse != NULL) {
      SseAccumFree (Sse);
      FreePool (Sse);
    }

    AsciiSPrint (
      Result->ErrorMessage,
      sizeof (Result->ErrorMessage),
      "%a",
      (HttpRsp.ErrorDetail[0] != '\0') ? HttpRsp.ErrorDetail : "HTTP transport error"
      );
    AgentHttpFreeResponse (&HttpRsp);
    return Status;
  }

  if ((Sse != NULL) && Sse->SawSseData) {
    UINTN    ValidTc        = 0;
    UINTN    OutIdx         = 0;
    BOOLEAN  StreamComplete = Sse->Done || (Sse->FinishReason[0] != '\0');

    Result->TotalTokens = Sse->TotalTokens;
    if (Sse->ContentBuf.Length > 0) {
      Result->AssistantText = AgentAsciiStrDup (Sse->ContentBuf.Data);
    }

    if (Sse->ReasoningBuf.Length > 0) {
      Result->ReasoningText = AgentAsciiStrDup (Sse->ReasoningBuf.Data);
    }

    if (StreamComplete) {
      for (Idx = 0; Idx < SSE_MAX_TOOL_CALLS; Idx++) {
        if (Sse->Tc[Idx].Used && (Sse->Tc[Idx].Name.Length > 0)) {
          ValidTc++;
        }
      }

      if (ValidTc > 0) {
        Result->ToolCalls = AllocateZeroPool (ValidTc * sizeof (LLM_TOOL_CALL));
        if (Result->ToolCalls != NULL) {
          for (Idx = 0; (Idx < SSE_MAX_TOOL_CALLS) && (OutIdx < ValidTc); Idx++) {
            if (Sse->Tc[Idx].Used && (Sse->Tc[Idx].Name.Length > 0)) {
              Result->ToolCalls[OutIdx].Id            = AgentAsciiStrDup ((Sse->Tc[Idx].Id.Length > 0) ? Sse->Tc[Idx].Id.Data : "call_0");
              Result->ToolCalls[OutIdx].Name          = AgentAsciiStrDup (Sse->Tc[Idx].Name.Data);
              Result->ToolCalls[OutIdx].ArgumentsJson = AgentAsciiStrDup ((Sse->Tc[Idx].Args.Length > 0) ? Sse->Tc[Idx].Args.Data : "{}");
              OutIdx++;
            }
          }

          Result->ToolCallCount = OutIdx;
        }
      }

      ProcessDsmlFallback (AllowTools, Result);
    }

    if (AgentAsciiStriCmp (Sse->FinishReason, "length") == 0) {
      AppendNoticeToString (
        &Result->AssistantText,
        AgentStr (STRING_TOKEN (STR_LLM_MAX_TOKENS))
        );
    } else if (!StreamComplete) {
      CHAR8  Notice[224];
      AsciiSPrint (
        Notice,
        sizeof (Notice),
        AgentStr (STRING_TOKEN (STR_LLM_STREAM_DROP_FMT)),
        (HttpRsp.TruncateReason[0] != '\0') ? HttpRsp.TruncateReason : "stream ended before [DONE]"
        );
      AppendNoticeToString (&Result->AssistantText, Notice);
    }

    Result->Success = TRUE;
    SseAccumFree (Sse);
    FreePool (Sse);
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_SUCCESS;
  }

  if (Sse != NULL) {
    SseAccumFree (Sse);
    FreePool (Sse);
  }

  if ((HttpRsp.Body == NULL) || (HttpRsp.BodyLength == 0)) {
    AsciiSPrint (Result->ErrorMessage, sizeof (Result->ErrorMessage), "Empty response body (HTTP %u)", (UINT32)HttpRsp.StatusCode);
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_DEVICE_ERROR;
  }

  Status = JsonParse (HttpRsp.Body, HttpRsp.BodyLength, &Root);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    AsciiSPrint (
      Result->ErrorMessage,
      sizeof (Result->ErrorMessage),
      "Invalid JSON response (HTTP %u)",
      (UINT32)HttpRsp.StatusCode
      );
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_DEVICE_ERROR;
  }

  ErrObj = JsonGetObjectField (Root, "error");
  if (ErrObj != NULL) {
    ErrMsg = JsonGetString (JsonGetObjectField (ErrObj, "message"));
    AsciiSPrint (
      Result->ErrorMessage,
      sizeof (Result->ErrorMessage),
      "API Error (%u): %a",
      (UINT32)HttpRsp.StatusCode,
      (ErrMsg != NULL) ? ErrMsg : "Unknown error"
      );
    JsonFree (Root);
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_DEVICE_ERROR;
  }

  if ((HttpRsp.StatusCode < 200) || (HttpRsp.StatusCode >= 300)) {
    AsciiSPrint (Result->ErrorMessage, sizeof (Result->ErrorMessage), "HTTP Status %u", (UINT32)HttpRsp.StatusCode);
    JsonFree (Root);
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_DEVICE_ERROR;
  }

  UsageObj = JsonGetObjectField (Root, "usage");
  if (UsageObj != NULL) {
    JsonGetInt (JsonGetObjectField (UsageObj, "total_tokens"), &Result->TotalTokens);
  }

  Choices = JsonGetObjectField (Root, "choices");
  Choice0 = JsonArrayGet (Choices, 0);
  MsgObj  = JsonGetObjectField (Choice0, "message");
  if (MsgObj == NULL) {
    AsciiSPrint (Result->ErrorMessage, sizeof (Result->ErrorMessage), "Missing choices[0].message in response");
    JsonFree (Root);
    AgentHttpFreeResponse (&HttpRsp);
    return EFI_DEVICE_ERROR;
  }

  ContentStr = JsonGetString (JsonGetObjectField (MsgObj, "content"));
  if (ContentStr != NULL) {
    Result->AssistantText = AgentAsciiStrDup (ContentStr);
  }

  ReasonStr = JsonGetString (JsonGetObjectField (MsgObj, "reasoning_content"));
  if (ReasonStr == NULL) {
    ReasonStr = JsonGetString (JsonGetObjectField (MsgObj, "reasoning"));
  }

  if ((ReasonStr != NULL) && (*ReasonStr != '\0')) {
    Result->ReasoningText = AgentAsciiStrDup (ReasonStr);
  }

  ToolCallsArr = JsonGetObjectField (MsgObj, "tool_calls");
  TcCount      = JsonArrayLen (ToolCallsArr);
  if (TcCount > 0) {
    if (TcCount > 32) {
      TcCount = 32;
    }

    Result->ToolCalls = AllocateZeroPool (TcCount * sizeof (LLM_TOOL_CALL));
    if (Result->ToolCalls != NULL) {
      for (Idx = 0; Idx < TcCount; Idx++) {
        CONST JSON_VALUE  *TcObj   = JsonArrayGet (ToolCallsArr, Idx);
        CONST JSON_VALUE  *FnObj   = JsonGetObjectField (TcObj, "function");
        CONST CHAR8       *TcId    = JsonGetString (JsonGetObjectField (TcObj, "id"));
        CONST CHAR8       *FnName  = JsonGetString (JsonGetObjectField (FnObj, "name"));
        CONST JSON_VALUE  *ArgsVal = JsonGetObjectField (FnObj, "arguments");
        CONST CHAR8       *ArgsStr = JsonGetString (ArgsVal);

        Result->ToolCalls[Idx].Id   = AgentAsciiStrDup ((TcId != NULL) ? TcId : "call_0");
        Result->ToolCalls[Idx].Name = AgentAsciiStrDup ((FnName != NULL) ? FnName : "");
        if (ArgsStr != NULL) {
          Result->ToolCalls[Idx].ArgumentsJson = AgentAsciiStrDup (ArgsStr);
        } else if (ArgsVal != NULL) {
          AGENT_STRBUF  Tmp;
          if (!EFI_ERROR (AgentStrBufInit (&Tmp, 128)) && !EFI_ERROR (JsonSerialize (ArgsVal, &Tmp))) {
            Result->ToolCalls[Idx].ArgumentsJson = Tmp.Data;
          } else {
            AgentStrBufFree (&Tmp);
            Result->ToolCalls[Idx].ArgumentsJson = AgentAsciiStrDup ("{}");
          }
        } else {
          Result->ToolCalls[Idx].ArgumentsJson = AgentAsciiStrDup ("{}");
        }

        Result->ToolCallCount++;
      }
    }
  }

  ProcessDsmlFallback (AllowTools, Result);

  {
    CONST CHAR8  *FinishStr = JsonGetString (JsonGetObjectField (Choice0, "finish_reason"));
    if ((FinishStr != NULL) && (AgentAsciiStriCmp (FinishStr, "length") == 0)) {
      AppendNoticeToString (
        &Result->AssistantText,
        AgentStr (STRING_TOKEN (STR_LLM_MAX_TOKENS))
        );
    } else if (HttpRsp.Truncated) {
      CHAR8  Notice[224];
      AsciiSPrint (
        Notice,
        sizeof (Notice),
        AgentStr (STRING_TOKEN (STR_LLM_INCOMPLETE_FMT)),
        (HttpRsp.TruncateReason[0] != '\0') ? HttpRsp.TruncateReason : "truncated"
        );
      AppendNoticeToString (&Result->AssistantText, Notice);
    }
  }

  Result->Success = TRUE;
  JsonFree (Root);
  AgentHttpFreeResponse (&HttpRsp);
  return EFI_SUCCESS;
}

VOID
AgentLlmFreeMessage (
  IN OUT LLM_MESSAGE  *Msg
  )
{
  UINTN  Idx;

  if (Msg == NULL) {
    return;
  }

  if (Msg->Content != NULL) {
    FreePool (Msg->Content);
    Msg->Content = NULL;
  }

  if (Msg->ToolCallId != NULL) {
    FreePool (Msg->ToolCallId);
    Msg->ToolCallId = NULL;
  }

  if (Msg->ToolName != NULL) {
    FreePool (Msg->ToolName);
    Msg->ToolName = NULL;
  }

  if (Msg->ToolCalls != NULL) {
    for (Idx = 0; Idx < Msg->ToolCallCount; Idx++) {
      if (Msg->ToolCalls[Idx].Id != NULL) {
        FreePool (Msg->ToolCalls[Idx].Id);
      }

      if (Msg->ToolCalls[Idx].Name != NULL) {
        FreePool (Msg->ToolCalls[Idx].Name);
      }

      if (Msg->ToolCalls[Idx].ArgumentsJson != NULL) {
        FreePool (Msg->ToolCalls[Idx].ArgumentsJson);
      }
    }

    FreePool (Msg->ToolCalls);
    Msg->ToolCalls = NULL;
  }

  Msg->ToolCallCount = 0;
}

VOID
AgentLlmFreeResult (
  IN OUT LLM_CHAT_RESULT  *Result
  )
{
  UINTN  Idx;

  if (Result == NULL) {
    return;
  }

  if (Result->AssistantText != NULL) {
    FreePool (Result->AssistantText);
    Result->AssistantText = NULL;
  }

  if (Result->ReasoningText != NULL) {
    FreePool (Result->ReasoningText);
    Result->ReasoningText = NULL;
  }

  if (Result->ToolCalls != NULL) {
    for (Idx = 0; Idx < Result->ToolCallCount; Idx++) {
      if (Result->ToolCalls[Idx].Id != NULL) {
        FreePool (Result->ToolCalls[Idx].Id);
      }

      if (Result->ToolCalls[Idx].Name != NULL) {
        FreePool (Result->ToolCalls[Idx].Name);
      }

      if (Result->ToolCalls[Idx].ArgumentsJson != NULL) {
        FreePool (Result->ToolCalls[Idx].ArgumentsJson);
      }
    }

    FreePool (Result->ToolCalls);
    Result->ToolCalls = NULL;
  }

  Result->ToolCallCount = 0;
}
