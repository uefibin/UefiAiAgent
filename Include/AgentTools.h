/** @file
  UEFI native tool registry, safety classification, and execution interface.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentJson.h"

typedef enum {
  TOOL_SAFE_READONLY = 0,
  TOOL_MUTATING,
  TOOL_HIGH_RISK
} AGENT_TOOL_SAFETY;

typedef EFI_STATUS (EFIAPI *AGENT_TOOL_EXEC_FN)(
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  );

typedef struct {
  CONST CHAR8          *Name;
  CONST CHAR8          *Description;
  CONST CHAR8          *ParametersSchemaJson;
  AGENT_TOOL_SAFETY    Safety;
  AGENT_TOOL_EXEC_FN   Execute;
} AGENT_TOOL_DEF;

UINTN
AgentToolsCount (
  VOID
  );

CONST AGENT_TOOL_DEF *
AgentToolsGet (
  IN UINTN  Index
  );

CONST AGENT_TOOL_DEF *
AgentToolsFind (
  IN CONST CHAR8  *Name
  );

EFI_STATUS
AgentToolsBuildOpenAiSchema (
  IN OUT AGENT_STRBUF  *Buf
  );

EFI_STATUS
AgentToolsExecute (
  IN  CONST CHAR8   *Name,
  IN  CONST CHAR8   *ArgsJson,
  OUT AGENT_STRBUF  *ResultJson
  );

BOOLEAN
AgentToolGetUint64 (
  IN  CONST JSON_VALUE  *Obj,
  IN  CONST CHAR8       *Key,
  OUT UINT64            *OutVal
  );

typedef VOID (EFIAPI *AGENT_TCC_STAGE_CB)(
  IN CONST CHAR8  *StageText
  );

VOID
AgentTccSetStageCallback (
  IN AGENT_TCC_STAGE_CB  Callback OPTIONAL
  );
