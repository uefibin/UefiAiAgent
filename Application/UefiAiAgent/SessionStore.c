/** @file
  UEFI NVRAM session storage (3 rotating slots under gUefiAiAgentPkgTokenSpaceGuid).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentSession.h"

#define SESSION_NV_MAGIC              SIGNATURE_32 ('U', 'A', 'S', '1')
#define SESSION_NV_VERSION            1U
#define SESSION_NVRAM_MAX_MIRROR_SLOTS 3U
#define SESSION_MAX_SLOT_BYTES        16384U
#define SESSION_ESP_MAX_SLOT_BYTES    (256U * 1024U)
#define SESSION_MIN_FREE_NVRAM        4096U
#define SESSION_LOW_NVRAM_THRESHOLD   24576U
#define SESSION_MAX_TOOL_SAVE_BYTES   768U
#define SESSION_MAX_TEXT_SAVE_BYTES   4096U
#define SESSION_ESP_TOOL_SAVE_BYTES   4096U
#define SESSION_ESP_TEXT_SAVE_BYTES   16384U
#define SESSION_MAX_TC_FIELD_BYTES    1024U
#define SESSION_COMPACT_MARKER        "[COMPACTED CONVERSATION CONTEXT]"

#pragma pack (1)
typedef struct {
  UINT32      Magic;
  UINT16      Version;
  UINT16      MsgCount;
  EFI_TIME    Timestamp;
  CHAR8       Model[64];
  CHAR8       Title[80];
  UINT32      TotalTokens;
  UINT32      Reserved;
} SESSION_NV_HEADER;

typedef struct {
  UINT8     Role;
  UINT8     ToolCallCount;
  UINT16    Reserved;
  UINT32    ContentLen;
  UINT32    ToolCallIdLen;
  UINT32    ToolNameLen;
} SESSION_NV_MSG_HDR;

typedef struct {
  UINT32    IdLen;
  UINT32    NameLen;
  UINT32    ArgsLen;
} SESSION_NV_TC_HDR;
#pragma pack ()

STATIC
VOID
GetSlotVarName (
  IN  UINTN   Slot,
  OUT CHAR16  *OutName,
  IN  UINTN   OutSizeBytes
  )
{
  UnicodeSPrint (OutName, OutSizeBytes, L"AiAgentSess%u", (UINT32)Slot);
}

STATIC
VOID
GetSlotEspPath (
  IN  UINTN   Slot,
  OUT CHAR16  *OutPath,
  IN  UINTN   OutSizeBytes
  )
{
  UnicodeSPrint (OutPath, OutSizeBytes, L"\\EFI\\AiAgent\\sessions\\slot%u.uas", (UINT32)(Slot + 1U));
}

STATIC
BOOLEAN
DeleteSlotEspFile (
  IN UINTN  Slot
  )
{
  EFI_FILE_PROTOCOL  *Root = NULL;
  EFI_FILE_PROTOCOL  *File = NULL;
  CHAR16             EspPath[64];
  BOOLEAN            Deleted = FALSE;

  if (Slot >= AGENT_SESSION_MAX_SLOTS) {
    return FALSE;
  }

  GetSlotEspPath (Slot, EspPath, sizeof (EspPath));
  if (EFI_ERROR (AgentOpenEspRoot (&Root)) || (Root == NULL)) {
    return FALSE;
  }

  if (!EFI_ERROR (Root->Open (Root, &File, EspPath, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)) && (File != NULL)) {
    if (!EFI_ERROR (File->Delete (File))) {
      Deleted = TRUE;
    }
  }

  Root->Close (Root);
  return Deleted;
}

STATIC
VOID
CopyAsciiTrunc (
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
SanitizeTitleLine (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST CHAR8  *Src
  )
{
  UINTN  Idx = 0;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }

  if (Src == NULL) {
    Dst[0] = '\0';
    return;
  }

  while ((*Src == ' ') || (*Src == '\t') || (*Src == '\r') || (*Src == '\n')) {
    Src++;
  }

  while ((*Src != '\0') && (Idx + 1 < DstSize)) {
    CHAR8  Ch = *Src++;
    if ((Ch == '\r') || (Ch == '\n') || (Ch == '\t')) {
      Ch = ' ';
    }

    Dst[Idx++] = Ch;
  }

  Dst[Idx] = '\0';
  Idx      = AgentUtf8SafeTruncLen (Dst, Idx);
  Dst[Idx] = '\0';

  while ((Idx > 0) && (Dst[Idx - 1] == ' ')) {
    Idx--;
  }

  Dst[Idx] = '\0';
}

STATIC
UINTN
CappedLen (
  IN CONST CHAR8  *Str,
  IN UINTN        MaxLen
  )
{
  if (Str == NULL) {
    return 0;
  }

  return AgentUtf8SafeTruncLen (Str, MaxLen);
}

STATIC
UINTN
MeasureMessageSerializedBytesEx (
  IN CONST LLM_MESSAGE  *Msg,
  IN UINTN              ToolCap,
  IN UINTN              TextCap
  )
{
  UINTN  MaxText;
  UINTN  Total;
  UINTN  TcIdx;
  UINTN  TcCnt;

  if (Msg == NULL) {
    return 0;
  }

  MaxText = (Msg->Role == LLM_ROLE_TOOL) ? ToolCap : TextCap;
  Total   = sizeof (SESSION_NV_MSG_HDR);
  Total  += CappedLen (Msg->Content, MaxText);
  Total  += CappedLen (Msg->ToolCallId, SESSION_MAX_TC_FIELD_BYTES);
  Total  += CappedLen (Msg->ToolName, SESSION_MAX_TC_FIELD_BYTES);

  TcCnt = (Msg->ToolCalls != NULL) ? Msg->ToolCallCount : 0;
  if (TcCnt > 64U) {
    TcCnt = 64U;
  }

  for (TcIdx = 0; TcIdx < TcCnt; TcIdx++) {
    Total += sizeof (SESSION_NV_TC_HDR);
    Total += CappedLen (Msg->ToolCalls[TcIdx].Id, SESSION_MAX_TC_FIELD_BYTES);
    Total += CappedLen (Msg->ToolCalls[TcIdx].Name, SESSION_MAX_TC_FIELD_BYTES);
    Total += CappedLen (Msg->ToolCalls[TcIdx].ArgumentsJson, SESSION_MAX_TC_FIELD_BYTES);
  }

  return Total;
}

STATIC
UINTN
MeasureMessageSerializedBytes (
  IN CONST LLM_MESSAGE  *Msg
  )
{
  return MeasureMessageSerializedBytesEx (Msg, SESSION_MAX_TOOL_SAVE_BYTES, SESSION_MAX_TEXT_SAVE_BYTES);
}

STATIC
VOID
AppendSerializedMessageEx (
  IN     CONST LLM_MESSAGE  *Msg,
  IN     UINTN              ToolCap,
  IN     UINTN              TextCap,
  IN OUT UINT8              *DstBuf,
  IN OUT UINTN              *Offset
  )
{
  SESSION_NV_MSG_HDR  MsgHdr;
  UINTN               MaxText;
  UINTN               ContentLen;
  UINTN               IdLen;
  UINTN               NameLen;
  UINTN               TcCnt;
  UINTN               TcIdx;

  MaxText    = (Msg->Role == LLM_ROLE_TOOL) ? ToolCap : TextCap;
  ContentLen = CappedLen (Msg->Content, MaxText);
  IdLen      = CappedLen (Msg->ToolCallId, SESSION_MAX_TC_FIELD_BYTES);
  NameLen    = CappedLen (Msg->ToolName, SESSION_MAX_TC_FIELD_BYTES);
  TcCnt      = (Msg->ToolCalls != NULL) ? Msg->ToolCallCount : 0;
  if (TcCnt > 64U) {
    TcCnt = 64U;
  }

  ZeroMem (&MsgHdr, sizeof (MsgHdr));
  MsgHdr.Role          = (UINT8)Msg->Role;
  MsgHdr.ToolCallCount = (UINT8)TcCnt;
  MsgHdr.ContentLen    = (UINT32)ContentLen;
  MsgHdr.ToolCallIdLen = (UINT32)IdLen;
  MsgHdr.ToolNameLen   = (UINT32)NameLen;

  CopyMem (DstBuf + *Offset, &MsgHdr, sizeof (MsgHdr));
  *Offset += sizeof (MsgHdr);

  if (ContentLen > 0) {
    CopyMem (DstBuf + *Offset, Msg->Content, ContentLen);
    *Offset += ContentLen;
  }

  if (IdLen > 0) {
    CopyMem (DstBuf + *Offset, Msg->ToolCallId, IdLen);
    *Offset += IdLen;
  }

  if (NameLen > 0) {
    CopyMem (DstBuf + *Offset, Msg->ToolName, NameLen);
    *Offset += NameLen;
  }

  for (TcIdx = 0; TcIdx < TcCnt; TcIdx++) {
    SESSION_NV_TC_HDR  TcHdr;
    UINTN              TcIdLen   = CappedLen (Msg->ToolCalls[TcIdx].Id, SESSION_MAX_TC_FIELD_BYTES);
    UINTN              TcNameLen = CappedLen (Msg->ToolCalls[TcIdx].Name, SESSION_MAX_TC_FIELD_BYTES);
    UINTN              TcArgsLen = CappedLen (Msg->ToolCalls[TcIdx].ArgumentsJson, SESSION_MAX_TC_FIELD_BYTES);

    ZeroMem (&TcHdr, sizeof (TcHdr));
    TcHdr.IdLen   = (UINT32)TcIdLen;
    TcHdr.NameLen = (UINT32)TcNameLen;
    TcHdr.ArgsLen = (UINT32)TcArgsLen;
    CopyMem (DstBuf + *Offset, &TcHdr, sizeof (TcHdr));
    *Offset += sizeof (TcHdr);

    if (TcIdLen > 0) {
      CopyMem (DstBuf + *Offset, Msg->ToolCalls[TcIdx].Id, TcIdLen);
      *Offset += TcIdLen;
    }

    if (TcNameLen > 0) {
      CopyMem (DstBuf + *Offset, Msg->ToolCalls[TcIdx].Name, TcNameLen);
      *Offset += TcNameLen;
    }

    if (TcArgsLen > 0) {
      CopyMem (DstBuf + *Offset, Msg->ToolCalls[TcIdx].ArgumentsJson, TcArgsLen);
      *Offset += TcArgsLen;
    }
  }
}

STATIC
VOID
AppendSerializedMessage (
  IN     CONST LLM_MESSAGE  *Msg,
  IN OUT UINT8              *DstBuf,
  IN OUT UINTN              *Offset
  )
{
  AppendSerializedMessageEx (Msg, SESSION_MAX_TOOL_SAVE_BYTES, SESSION_MAX_TEXT_SAVE_BYTES, DstBuf, Offset);
}

STATIC
INTN
CompareEfiTime (
  IN CONST EFI_TIME  *A,
  IN CONST EFI_TIME  *B
  )
{
  if (A->Year != B->Year) return (A->Year > B->Year) ? 1 : -1;
  if (A->Month != B->Month) return (A->Month > B->Month) ? 1 : -1;
  if (A->Day != B->Day) return (A->Day > B->Day) ? 1 : -1;
  if (A->Hour != B->Hour) return (A->Hour > B->Hour) ? 1 : -1;
  if (A->Minute != B->Minute) return (A->Minute > B->Minute) ? 1 : -1;
  if (A->Second != B->Second) return (A->Second > B->Second) ? 1 : -1;
  return 0;
}

VOID
AgentSessionQueryNvramSpace (
  OUT UINT64  *OutRemainingBytes,
  OUT UINT64  *OutMaxVarSize
  )
{
  UINT64      MaxStorage = 0;
  UINT64      Remaining  = 0;
  UINT64      MaxVar     = 0;
  EFI_STATUS  Status;

  Status = gRT->QueryVariableInfo (
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  &MaxStorage,
                  &Remaining,
                  &MaxVar
                  );
  if (EFI_ERROR (Status)) {
    Remaining = 0;
    MaxVar    = 0;
  }

  if (OutRemainingBytes != NULL) {
    *OutRemainingBytes = Remaining;
  }

  if (OutMaxVarSize != NULL) {
    *OutMaxVarSize = MaxVar;
  }
}

EFI_STATUS
AgentSessionSaveSlotEx (
  IN  UINTN              Slot,
  IN  CONST CHAR8        *Model,
  IN  CONST CHAR8        *CustomTitle OPTIONAL,
  IN  UINT32             TotalTokens,
  IN  CONST LLM_MESSAGE  *History,
  IN  UINTN              HistoryCount,
  IN  BOOLEAN            WriteNvram,
  OUT UINTN              *OutBytesWritten OPTIONAL,
  OUT CHAR8              *OutVarName OPTIONAL,
  IN  UINTN              OutVarNameSize
  )
{
  UINT64             MaxStorage = 0;
  UINT64             Remaining  = 0;
  UINT64             MaxVarSize = 0;
  UINT32             Attrs;
  EFI_STATUS         NvStatus   = EFI_NOT_READY;
  EFI_STATUS         EspStatus  = EFI_NOT_READY;
  UINTN              EspBytes   = 0;
  UINTN              Budget;
  BOOLEAN            PinCompact;
  UINTN              ScanStart;
  UINTN              *GroupStart = NULL;
  UINTN              *GroupEnd   = NULL;
  UINTN              *GroupBytes = NULL;
  UINTN              NumGroups   = 0;
  UINTN              Idx;
  UINTN              UsedBytes;
  UINTN              FirstKeptGroup;
  UINTN              KeepMsgCount;
  SESSION_NV_HEADER  BaseHdr;
  UINT8              *Blob = NULL;
  UINTN              Offset;
  CHAR16             VarName[24];
  UINT32             SlotIdxU32;
  UINTN              CompactMsgBytes = 0;

  if (OutBytesWritten != NULL) {
    *OutBytesWritten = 0;
  }

  if ((OutVarName != NULL) && (OutVarNameSize > 0)) {
    OutVarName[0] = '\0';
  }

  if ((Slot >= AGENT_SESSION_MAX_SLOTS) || (History == NULL) || (HistoryCount <= 1)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&BaseHdr, sizeof (BaseHdr));
  BaseHdr.Magic       = SESSION_NV_MAGIC;
  BaseHdr.Version     = SESSION_NV_VERSION;
  BaseHdr.TotalTokens = TotalTokens;
  gRT->GetTime (&BaseHdr.Timestamp, NULL);
  CopyAsciiTrunc (BaseHdr.Model, sizeof (BaseHdr.Model), Model);

  if ((CustomTitle != NULL) && (*CustomTitle != '\0')) {
    SanitizeTitleLine (BaseHdr.Title, sizeof (BaseHdr.Title), CustomTitle);
  } else {
    CONST CHAR8  *FoundTitle = NULL;
    for (Idx = 1; Idx < HistoryCount; Idx++) {
      if ((History[Idx].Role == LLM_ROLE_USER) &&
          (History[Idx].Content != NULL) &&
          (AsciiStrnCmp (History[Idx].Content, SESSION_COMPACT_MARKER, AsciiStrLen (SESSION_COMPACT_MARKER)) != 0))
      {
        FoundTitle = History[Idx].Content;
        break;
      }
    }

    if (FoundTitle == NULL) {
      FoundTitle = (HistoryCount > 1) ? History[1].Content : "(session)";
    }

    SanitizeTitleLine (BaseHdr.Title, sizeof (BaseHdr.Title), FoundTitle);
    if (BaseHdr.Title[0] == '\0') {
      CopyAsciiTrunc (BaseHdr.Title, sizeof (BaseHdr.Title), "(session)");
    }
  }

  // Always write the full-fidelity mirror on ESP (\EFI\AiAgent\sessions\slot<1..3>.uas)
  // first, independently of NVRAM space or WriteNvram flag.
  {
    UINTN   EspTotal = sizeof (SESSION_NV_HEADER);
    UINTN   EspIdx;
    UINTN   EspStart = 1U;
    UINT8   *EspBlob;
    UINTN   EspOff;
    CHAR16  EspPath[64];

    for (EspIdx = HistoryCount; EspIdx > 1; EspIdx--) {
      UINTN  Mb = MeasureMessageSerializedBytesEx (&History[EspIdx - 1], SESSION_ESP_TOOL_SAVE_BYTES, SESSION_ESP_TEXT_SAVE_BYTES);
      if (EspTotal + Mb > SESSION_ESP_MAX_SLOT_BYTES) {
        EspStart = EspIdx;
        break;
      }

      EspTotal += Mb;
    }

    // Keep EspStart aligned to start of a non-tool message so tool chains stay intact.
    while ((EspStart < HistoryCount) && (History[EspStart].Role == LLM_ROLE_TOOL)) {
      EspTotal -= MeasureMessageSerializedBytesEx (&History[EspStart], SESSION_ESP_TOOL_SAVE_BYTES, SESSION_ESP_TEXT_SAVE_BYTES);
      EspStart++;
    }

    if ((EspStart < HistoryCount) && (EspTotal > sizeof (SESSION_NV_HEADER))) {
      EspBlob = AllocateZeroPool (EspTotal);
      if (EspBlob != NULL) {
        SESSION_NV_HEADER  EspHdr;
        CopyMem (&EspHdr, &BaseHdr, sizeof (EspHdr));
        EspHdr.MsgCount = (UINT16)(HistoryCount - EspStart);
        CopyMem (EspBlob, &EspHdr, sizeof (EspHdr));
        EspOff = sizeof (EspHdr);
        for (EspIdx = EspStart; EspIdx < HistoryCount; EspIdx++) {
          AppendSerializedMessageEx (&History[EspIdx], SESSION_ESP_TOOL_SAVE_BYTES, SESSION_ESP_TEXT_SAVE_BYTES, EspBlob, &EspOff);
        }

        GetSlotEspPath (Slot, EspPath, sizeof (EspPath));
        EspStatus = AgentWriteFileToEsp (EspPath, EspBlob, EspOff);
        if (!EFI_ERROR (EspStatus)) {
          EspBytes = EspOff;
        }

        FreePool (EspBlob);
      } else {
        EspStatus = EFI_OUT_OF_RESOURCES;
      }
    }
  }

  // Write to NVRAM when requested (capped to first SESSION_NVRAM_MAX_MIRROR_SLOTS to limit NVRAM wear),
  // or as fallback if ESP write failed.
  if ((WriteNvram && (Slot < SESSION_NVRAM_MAX_MIRROR_SLOTS)) || EFI_ERROR (EspStatus)) {
    EFI_STATUS  QSt;

    Attrs = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    QSt   = gRT->QueryVariableInfo (Attrs, &MaxStorage, &Remaining, &MaxVarSize);
    if (EFI_ERROR (QSt)) {
      Attrs = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS;
      QSt   = gRT->QueryVariableInfo (Attrs, &MaxStorage, &Remaining, &MaxVarSize);
    }

    Budget = SESSION_MAX_SLOT_BYTES;
    if (!EFI_ERROR (QSt)) {
      if (Remaining < SESSION_MIN_FREE_NVRAM) {
        NvStatus = EFI_OUT_OF_RESOURCES;
        Budget   = 0;
      } else {
        if ((MaxVarSize > 512ULL) && ((MaxVarSize - 256ULL) < (UINT64)Budget)) {
          Budget = (UINTN)(MaxVarSize - 256ULL);
        }

        if (Remaining < SESSION_LOW_NVRAM_THRESHOLD) {
          UINTN  ThirdRem = (UINTN)DivU64x32 (Remaining, 3U);
          if (ThirdRem < Budget) {
            Budget = ThirdRem;
          }
        }
      }
    } else {
      Attrs = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    }

    if (Budget > sizeof (SESSION_NV_HEADER) + 64U) {
      GroupStart = AllocateZeroPool (HistoryCount * sizeof (UINTN));
      GroupEnd   = AllocateZeroPool (HistoryCount * sizeof (UINTN));
      GroupBytes = AllocateZeroPool (HistoryCount * sizeof (UINTN));
      if ((GroupStart == NULL) || (GroupEnd == NULL) || (GroupBytes == NULL)) {
        if (GroupStart != NULL) FreePool (GroupStart);
        if (GroupEnd != NULL) FreePool (GroupEnd);
        if (GroupBytes != NULL) FreePool (GroupBytes);
        NvStatus = EFI_OUT_OF_RESOURCES;
      } else {
        {
          UINTN  CompactIdx = 0;
          UINTN  ScanIdx;
          for (ScanIdx = HistoryCount; ScanIdx > 1; ScanIdx--) {
            CONST LLM_MESSAGE  *Cm = &History[ScanIdx - 1];
            if ((Cm->Role == LLM_ROLE_USER) &&
                (Cm->Content != NULL) &&
                (AsciiStrnCmp (Cm->Content, SESSION_COMPACT_MARKER, AsciiStrLen (SESSION_COMPACT_MARKER)) == 0))
            {
              CompactIdx = ScanIdx - 1;
              break;
            }
          }

          PinCompact = (CompactIdx >= 1U);
          if (PinCompact) {
            CompactMsgBytes = MeasureMessageSerializedBytes (&History[CompactIdx]);
            if (sizeof (SESSION_NV_HEADER) + CompactMsgBytes > Budget) {
              PinCompact = FALSE;
            }
          }

          ScanStart = PinCompact ? (CompactIdx + 1U) : 1U;
          Idx       = ScanStart;
          while (Idx < HistoryCount) {
            UINTN  End   = Idx + 1;
            UINTN  Bytes = 0;
            UINTN  M;

            if ((History[Idx].Role == LLM_ROLE_ASSISTANT) && (History[Idx].ToolCallCount > 0)) {
              while ((End < HistoryCount) && (History[End].Role == LLM_ROLE_TOOL)) {
                End++;
              }
            }

            for (M = Idx; M < End; M++) {
              Bytes += MeasureMessageSerializedBytes (&History[M]);
            }

            GroupStart[NumGroups] = Idx;
            GroupEnd[NumGroups]   = End;
            GroupBytes[NumGroups] = Bytes;
            NumGroups++;
            Idx = End;
          }

          UsedBytes      = sizeof (SESSION_NV_HEADER) + (PinCompact ? CompactMsgBytes : 0U);
          FirstKeptGroup = NumGroups;
          while (FirstKeptGroup > 0) {
            UINTN  Cand = FirstKeptGroup - 1;
            if (UsedBytes + GroupBytes[Cand] > Budget) {
              break;
            }

            UsedBytes     += GroupBytes[Cand];
            FirstKeptGroup = Cand;
          }

          KeepMsgCount = PinCompact ? 1U : 0U;
          for (Idx = FirstKeptGroup; Idx < NumGroups; Idx++) {
            KeepMsgCount += (GroupEnd[Idx] - GroupStart[Idx]);
          }

          if (KeepMsgCount == 0) {
            FreePool (GroupStart);
            FreePool (GroupEnd);
            FreePool (GroupBytes);
            NvStatus = EFI_BUFFER_TOO_SMALL;
          } else {
            Blob = AllocateZeroPool (UsedBytes);
            if (Blob == NULL) {
              FreePool (GroupStart);
              FreePool (GroupEnd);
              FreePool (GroupBytes);
              NvStatus = EFI_OUT_OF_RESOURCES;
            } else {
              SESSION_NV_HEADER  NvHdr;
              CopyMem (&NvHdr, &BaseHdr, sizeof (NvHdr));
              NvHdr.MsgCount = (UINT16)KeepMsgCount;
              CopyMem (Blob, &NvHdr, sizeof (NvHdr));
              Offset = sizeof (NvHdr);

              if (PinCompact) {
                AppendSerializedMessage (&History[CompactIdx], Blob, &Offset);
              }

            for (Idx = FirstKeptGroup; Idx < NumGroups; Idx++) {
              UINTN  M;
              for (M = GroupStart[Idx]; M < GroupEnd[Idx]; M++) {
                AppendSerializedMessage (&History[M], Blob, &Offset);
              }
            }

            FreePool (GroupStart);
            FreePool (GroupEnd);
            FreePool (GroupBytes);

            GetSlotVarName (Slot, VarName, sizeof (VarName));
            NvStatus = gRT->SetVariable (VarName, &gUefiAiAgentPkgTokenSpaceGuid, Attrs, Offset, Blob);
            if ((NvStatus == EFI_INVALID_PARAMETER) || (NvStatus == EFI_SECURITY_VIOLATION)) {
              Attrs    = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS;
              NvStatus = gRT->SetVariable (VarName, &gUefiAiAgentPkgTokenSpaceGuid, Attrs, Offset, Blob);
            }

            FreePool (Blob);

            if (!EFI_ERROR (NvStatus)) {
              SlotIdxU32 = (UINT32)Slot;
              gRT->SetVariable (L"AiAgentSessIdx", &gUefiAiAgentPkgTokenSpaceGuid, Attrs, sizeof (SlotIdxU32), &SlotIdxU32);
              if (OutBytesWritten != NULL) {
                *OutBytesWritten = Offset;
              }

              if ((OutVarName != NULL) && (OutVarNameSize > 0)) {
                AsciiSPrint (OutVarName, OutVarNameSize, "AiAgentSess%u", (UINT32)Slot);
              }
            }
          }
        }
        }
      }
    } else if (NvStatus == EFI_NOT_READY) {
      NvStatus = EFI_OUT_OF_RESOURCES;
    }
  }

  if (EFI_ERROR (NvStatus) && !EFI_ERROR (EspStatus)) {
    if (OutBytesWritten != NULL) {
      *OutBytesWritten = EspBytes;
    }

    if ((OutVarName != NULL) && (OutVarNameSize > 0)) {
      AsciiSPrint (OutVarName, OutVarNameSize, "ESP:slot%u.uas", (UINT32)(Slot + 1U));
    }
  }

  if (!EFI_ERROR (NvStatus) || !EFI_ERROR (EspStatus)) {
    return EFI_SUCCESS;
  }

  return (NvStatus != EFI_NOT_READY) ? NvStatus : EspStatus;
}

EFI_STATUS
AgentSessionSaveSlot (
  IN  UINTN              Slot,
  IN  CONST CHAR8        *Model,
  IN  CONST CHAR8        *CustomTitle OPTIONAL,
  IN  UINT32             TotalTokens,
  IN  CONST LLM_MESSAGE  *History,
  IN  UINTN              HistoryCount,
  OUT UINTN              *OutBytesWritten OPTIONAL,
  OUT CHAR8              *OutVarName OPTIONAL,
  IN  UINTN              OutVarNameSize
  )
{
  return AgentSessionSaveSlotEx (
           Slot,
           Model,
           CustomTitle,
           TotalTokens,
           History,
           HistoryCount,
           TRUE,
           OutBytesWritten,
           OutVarName,
           OutVarNameSize
           );
}

STATIC
EFI_STATUS
ReadSlotBlob (
  IN  UINTN  Slot,
  OUT UINT8  **OutBlob,
  OUT UINTN  *OutSize
  )
{
  CHAR16             VarName[24];
  CHAR16             EspPath[64];
  UINTN              NvSize  = 0;
  UINT8              *NvBuf  = NULL;
  VOID               *EspRaw = NULL;
  UINTN              EspSize = 0;
  EFI_STATUS         NvSt;
  EFI_STATUS         EspSt;
  BOOLEAN            NvOk  = FALSE;
  BOOLEAN            EspOk = FALSE;
  SESSION_NV_HEADER  NvHdr;
  SESSION_NV_HEADER  EspHdr;

  *OutBlob = NULL;
  *OutSize = 0;
  if (Slot >= AGENT_SESSION_MAX_SLOTS) {
    return EFI_INVALID_PARAMETER;
  }

  GetSlotVarName (Slot, VarName, sizeof (VarName));
  NvSt = gRT->GetVariable (VarName, &gUefiAiAgentPkgTokenSpaceGuid, NULL, &NvSize, NULL);
  if ((NvSt == EFI_BUFFER_TOO_SMALL) && (NvSize >= sizeof (SESSION_NV_HEADER)) && (NvSize <= 65536U)) {
    NvBuf = AllocateZeroPool (NvSize);
    if (NvBuf != NULL) {
      if (!EFI_ERROR (gRT->GetVariable (VarName, &gUefiAiAgentPkgTokenSpaceGuid, NULL, &NvSize, NvBuf))) {
        CopyMem (&NvHdr, NvBuf, sizeof (NvHdr));
        if ((NvHdr.Magic == SESSION_NV_MAGIC) && (NvHdr.Version == SESSION_NV_VERSION)) {
          NvOk = TRUE;
        }
      }

      if (!NvOk) {
        FreePool (NvBuf);
        NvBuf = NULL;
      }
    }
  }

  GetSlotEspPath (Slot, EspPath, sizeof (EspPath));
  EspSt = AgentReadFileFromEsp (EspPath, SESSION_ESP_MAX_SLOT_BYTES, &EspRaw, &EspSize);
  if (!EFI_ERROR (EspSt) && (EspRaw != NULL) && (EspSize >= sizeof (SESSION_NV_HEADER))) {
    CopyMem (&EspHdr, EspRaw, sizeof (EspHdr));
    if ((EspHdr.Magic == SESSION_NV_MAGIC) && (EspHdr.Version == SESSION_NV_VERSION)) {
      EspOk = TRUE;
    }
  }

  if (EspOk && (!NvOk || (CompareEfiTime (&EspHdr.Timestamp, &NvHdr.Timestamp) >= 0))) {
    if (NvBuf != NULL) {
      FreePool (NvBuf);
    }

    *OutBlob = (UINT8 *)EspRaw;
    *OutSize = EspSize;
    return EFI_SUCCESS;
  }

  if (EspRaw != NULL) {
    FreePool (EspRaw);
  }

  if (NvOk) {
    *OutBlob = NvBuf;
    *OutSize = NvSize;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

STATIC
CHAR8 *
AllocReadAsciiSlice (
  IN  CONST UINT8  *Blob,
  IN  UINTN        BlobSize,
  IN OUT UINTN     *Offset,
  IN  UINTN        SliceLen
  )
{
  CHAR8  *Str;

  if ((SliceLen > BlobSize) || (*Offset + SliceLen > BlobSize)) {
    return NULL;
  }

  Str = AllocateZeroPool (SliceLen + 1);
  if (Str == NULL) {
    return NULL;
  }

  if (SliceLen > 0) {
    CopyMem (Str, Blob + *Offset, SliceLen);
    *Offset += SliceLen;
  }

  Str[SliceLen] = '\0';
  return Str;
}

EFI_STATUS
AgentSessionGetSlotInfo (
  IN  UINTN                    Slot,
  OUT AGENT_SESSION_SLOT_INFO  *OutInfo
  )
{
  EFI_STATUS         Status;
  UINT8              *Blob = NULL;
  UINTN              Size  = 0;
  SESSION_NV_HEADER  Hdr;

  if (OutInfo == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (OutInfo, sizeof (*OutInfo));
  OutInfo->Slot = Slot;

  Status = ReadSlotBlob (Slot, &Blob, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CopyMem (&Hdr, Blob, sizeof (Hdr));
  FreePool (Blob);

  if ((Hdr.Magic != SESSION_NV_MAGIC) || (Hdr.Version != SESSION_NV_VERSION)) {
    return EFI_COMPROMISED_DATA;
  }

  OutInfo->Exists      = TRUE;
  OutInfo->Slot        = Slot;
  OutInfo->MsgCount    = Hdr.MsgCount;
  OutInfo->ByteSize    = (UINT32)Size;
  OutInfo->TotalTokens = Hdr.TotalTokens;
  CopyMem (&OutInfo->Timestamp, &Hdr.Timestamp, sizeof (EFI_TIME));
  CopyAsciiTrunc (OutInfo->Model, sizeof (OutInfo->Model), Hdr.Model);
  CopyAsciiTrunc (OutInfo->Title, sizeof (OutInfo->Title), Hdr.Title);
  return EFI_SUCCESS;
}

EFI_STATUS
AgentSessionLoadSlot (
  IN  UINTN                    Slot,
  OUT LLM_MESSAGE              *OutHistory,
  IN  UINTN                    MaxMessages,
  OUT UINTN                    *OutCount,
  OUT AGENT_SESSION_SLOT_INFO  *OutInfo OPTIONAL
  )
{
  EFI_STATUS         Status;
  UINT8              *Blob = NULL;
  UINTN              Size  = 0;
  SESSION_NV_HEADER  Hdr;
  UINTN              Offset;
  UINTN              Loaded = 0;
  UINTN              Idx;

  if ((OutHistory == NULL) || (OutCount == NULL) || (MaxMessages == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  *OutCount = 0;
  if (OutInfo != NULL) {
    ZeroMem (OutInfo, sizeof (*OutInfo));
    OutInfo->Slot = Slot;
  }

  Status = ReadSlotBlob (Slot, &Blob, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CopyMem (&Hdr, Blob, sizeof (Hdr));
  if ((Hdr.Magic != SESSION_NV_MAGIC) || (Hdr.Version != SESSION_NV_VERSION)) {
    FreePool (Blob);
    return EFI_COMPROMISED_DATA;
  }

  Offset = sizeof (Hdr);
  for (Idx = 0; (Idx < Hdr.MsgCount) && (Loaded < MaxMessages); Idx++) {
    SESSION_NV_MSG_HDR  MsgHdr;
    LLM_MESSAGE         *Dst = &OutHistory[Loaded];
    UINTN               TcIdx;

    if (Offset + sizeof (MsgHdr) > Size) {
      Status = EFI_COMPROMISED_DATA;
      goto FailCleanup;
    }

    CopyMem (&MsgHdr, Blob + Offset, sizeof (MsgHdr));
    Offset += sizeof (MsgHdr);

    if (MsgHdr.Role > (UINT8)LLM_ROLE_TOOL) {
      Status = EFI_COMPROMISED_DATA;
      goto FailCleanup;
    }

    ZeroMem (Dst, sizeof (*Dst));
    Dst->Role = (LLM_ROLE)MsgHdr.Role;
    Loaded++;

    if (MsgHdr.ContentLen > 0) {
      Dst->Content = AllocReadAsciiSlice (Blob, Size, &Offset, MsgHdr.ContentLen);
      if (Dst->Content == NULL) {
        Status = EFI_COMPROMISED_DATA;
        goto FailCleanup;
      }
    }

    if (MsgHdr.ToolCallIdLen > 0) {
      Dst->ToolCallId = AllocReadAsciiSlice (Blob, Size, &Offset, MsgHdr.ToolCallIdLen);
      if (Dst->ToolCallId == NULL) {
        Status = EFI_COMPROMISED_DATA;
        goto FailCleanup;
      }
    }

    if (MsgHdr.ToolNameLen > 0) {
      Dst->ToolName = AllocReadAsciiSlice (Blob, Size, &Offset, MsgHdr.ToolNameLen);
      if (Dst->ToolName == NULL) {
        Status = EFI_COMPROMISED_DATA;
        goto FailCleanup;
      }
    }

    if (MsgHdr.ToolCallCount > 0) {
      if (MsgHdr.ToolCallCount > 64U) {
        Status = EFI_COMPROMISED_DATA;
        goto FailCleanup;
      }

      Dst->ToolCalls = AllocateZeroPool (MsgHdr.ToolCallCount * sizeof (LLM_TOOL_CALL));
      if (Dst->ToolCalls == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        goto FailCleanup;
      }

      Dst->ToolCallCount = MsgHdr.ToolCallCount;
      for (TcIdx = 0; TcIdx < MsgHdr.ToolCallCount; TcIdx++) {
        SESSION_NV_TC_HDR  TcHdr;
        if (Offset + sizeof (TcHdr) > Size) {
          Status = EFI_COMPROMISED_DATA;
          goto FailCleanup;
        }

        CopyMem (&TcHdr, Blob + Offset, sizeof (TcHdr));
        Offset += sizeof (TcHdr);

        if (TcHdr.IdLen > 0) {
          Dst->ToolCalls[TcIdx].Id = AllocReadAsciiSlice (Blob, Size, &Offset, TcHdr.IdLen);
          if (Dst->ToolCalls[TcIdx].Id == NULL) {
            Status = EFI_COMPROMISED_DATA;
            goto FailCleanup;
          }
        }

        if (TcHdr.NameLen > 0) {
          Dst->ToolCalls[TcIdx].Name = AllocReadAsciiSlice (Blob, Size, &Offset, TcHdr.NameLen);
          if (Dst->ToolCalls[TcIdx].Name == NULL) {
            Status = EFI_COMPROMISED_DATA;
            goto FailCleanup;
          }
        }

        if (TcHdr.ArgsLen > 0) {
          Dst->ToolCalls[TcIdx].ArgumentsJson = AllocReadAsciiSlice (Blob, Size, &Offset, TcHdr.ArgsLen);
          if (Dst->ToolCalls[TcIdx].ArgumentsJson == NULL) {
            Status = EFI_COMPROMISED_DATA;
            goto FailCleanup;
          }
        }
      }
    }
  }

  FreePool (Blob);
  *OutCount = Loaded;

  if (OutInfo != NULL) {
    OutInfo->Exists      = TRUE;
    OutInfo->Slot        = Slot;
    OutInfo->MsgCount    = Hdr.MsgCount;
    OutInfo->ByteSize    = (UINT32)Size;
    OutInfo->TotalTokens = Hdr.TotalTokens;
    CopyMem (&OutInfo->Timestamp, &Hdr.Timestamp, sizeof (EFI_TIME));
    CopyAsciiTrunc (OutInfo->Model, sizeof (OutInfo->Model), Hdr.Model);
    CopyAsciiTrunc (OutInfo->Title, sizeof (OutInfo->Title), Hdr.Title);
  }

  return EFI_SUCCESS;

FailCleanup:
  FreePool (Blob);
  for (Idx = 0; Idx < Loaded; Idx++) {
    AgentLlmFreeMessage (&OutHistory[Idx]);
  }

  return Status;
}

BOOLEAN
AgentSessionFindLatestSlot (
  OUT UINTN                    *OutSlot,
  OUT AGENT_SESSION_SLOT_INFO  *OutInfo OPTIONAL
  )
{
  UINT32                   IdxVal   = 0;
  UINTN                    IdxSize  = sizeof (IdxVal);
  BOOLEAN                  HasNvIdx = FALSE;
  AGENT_SESSION_SLOT_INFO  Best;
  BOOLEAN                  Found = FALSE;
  UINTN                    S;

  if (!EFI_ERROR (gRT->GetVariable (L"AiAgentSessIdx", &gUefiAiAgentPkgTokenSpaceGuid, NULL, &IdxSize, &IdxVal)) &&
      (IdxSize == sizeof (IdxVal)) &&
      (IdxVal < AGENT_SESSION_MAX_SLOTS))
  {
    HasNvIdx = TRUE;
  }

  ZeroMem (&Best, sizeof (Best));
  for (S = 0; S < AGENT_SESSION_MAX_SLOTS; S++) {
    AGENT_SESSION_SLOT_INFO  Cur;
    if (!EFI_ERROR (AgentSessionGetSlotInfo (S, &Cur)) && Cur.Exists) {
      BOOLEAN  Take = FALSE;
      if (!Found) {
        Take = TRUE;
      } else {
        INTN  Cmp = CompareEfiTime (&Cur.Timestamp, &Best.Timestamp);
        if (Cmp > 0) {
          Take = TRUE;
        } else if ((Cmp == 0) && HasNvIdx && (S == (UINTN)IdxVal)) {
          Take = TRUE;
        } else if ((Cur.Timestamp.Year == 0) && (Best.Timestamp.Year == 0) && HasNvIdx && (S == (UINTN)IdxVal)) {
          Take = TRUE;
        }
      }

      if (Take) {
        CopyMem (&Best, &Cur, sizeof (Best));
        Found = TRUE;
      }
    }
  }

  if (Found) {
    if (OutSlot != NULL) {
      *OutSlot = Best.Slot;
    }

    if (OutInfo != NULL) {
      CopyMem (OutInfo, &Best, sizeof (Best));
    }
  }

  return Found;
}

UINTN
AgentSessionPickNextSlot (
  VOID
  )
{
  UINTN                    S;
  UINTN                    OldestSlot = 0;
  BOOLEAN                  HasOldest  = FALSE;
  AGENT_SESSION_SLOT_INFO  Oldest;

  ZeroMem (&Oldest, sizeof (Oldest));

  for (S = 0; S < AGENT_SESSION_MAX_SLOTS; S++) {
    AGENT_SESSION_SLOT_INFO  Cur;
    if (EFI_ERROR (AgentSessionGetSlotInfo (S, &Cur)) || !Cur.Exists) {
      return S;
    }

    if (!HasOldest || (CompareEfiTime (&Cur.Timestamp, &Oldest.Timestamp) < 0)) {
      CopyMem (&Oldest, &Cur, sizeof (Oldest));
      OldestSlot = S;
      HasOldest  = TRUE;
    }
  }

  return OldestSlot;
}

EFI_STATUS
AgentSessionDeleteSlot (
  IN UINTN  Slot
  )
{
  CHAR16      VarName[24];
  BOOLEAN     EspDeleted;
  EFI_STATUS  NvSt;

  if (Slot >= AGENT_SESSION_MAX_SLOTS) {
    return EFI_INVALID_PARAMETER;
  }

  GetSlotVarName (Slot, VarName, sizeof (VarName));
  EspDeleted = DeleteSlotEspFile (Slot);
  NvSt       = gRT->SetVariable (VarName, &gUefiAiAgentPkgTokenSpaceGuid, 0, 0, NULL);
  return (EspDeleted || !EFI_ERROR (NvSt)) ? EFI_SUCCESS : NvSt;
}

VOID
AgentSessionDeleteAll (
  VOID
  )
{
  UINTN  S;

  for (S = 0; S < AGENT_SESSION_MAX_SLOTS; S++) {
    (VOID)AgentSessionDeleteSlot (S);
  }

  (VOID)gRT->SetVariable (L"AiAgentSessIdx", &gUefiAiAgentPkgTokenSpaceGuid, 0, 0, NULL);
}
