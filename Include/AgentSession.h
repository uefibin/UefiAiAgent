/** @file
  UEFI NVRAM & ESP session persistence (rotating 12-slot storage with NVRAM mirror).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentLlm.h"

#define AGENT_SESSION_MAX_SLOTS  12U

typedef struct {
  BOOLEAN     Exists;
  UINTN       Slot;
  UINT16      MsgCount;
  UINT32      ByteSize;
  UINT32      TotalTokens;
  EFI_TIME    Timestamp;
  CHAR8       Model[64];
  CHAR8       Title[80];
} AGENT_SESSION_SLOT_INFO;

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
  );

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
  );

EFI_STATUS
AgentSessionLoadSlot (
  IN  UINTN                    Slot,
  OUT LLM_MESSAGE              *OutHistory,
  IN  UINTN                    MaxMessages,
  OUT UINTN                    *OutCount,
  OUT AGENT_SESSION_SLOT_INFO  *OutInfo OPTIONAL
  );

EFI_STATUS
AgentSessionGetSlotInfo (
  IN  UINTN                    Slot,
  OUT AGENT_SESSION_SLOT_INFO  *OutInfo
  );

BOOLEAN
AgentSessionFindLatestSlot (
  OUT UINTN                    *OutSlot,
  OUT AGENT_SESSION_SLOT_INFO  *OutInfo OPTIONAL
  );

UINTN
AgentSessionPickNextSlot (
  VOID
  );

EFI_STATUS
AgentSessionDeleteSlot (
  IN UINTN  Slot
  );

VOID
AgentSessionDeleteAll (
  VOID
  );

VOID
AgentSessionQueryNvramSpace (
  OUT UINT64  *OutRemainingBytes,
  OUT UINT64  *OutMaxVarSize
  );
