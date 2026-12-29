/** @file
  GOP graphical user interface (with SimpleTextOut fallback) for UEFI AI Agent.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentConfig.h"
#include "AgentSession.h"

typedef enum {
  MSG_USER = 0,
  MSG_AI,
  MSG_REASONING,
  MSG_TOOL_CALL,
  MSG_TOOL_RESULT,
  MSG_SYSTEM,
  MSG_ERROR
} AGENT_MSG_ROLE;

typedef struct {
  CHAR8      UefiVersion[32];
  CHAR8      FirmwareVendor[64];
  UINT64     TotalRamMb;
  UINTN      PciDeviceCount;
  CHAR8      Ipv4Addr[32];
  BOOLEAN    LinkUp;
  CHAR8      TlsCaStatus[64];
  BOOLEAN    TlsReady;
} AGENT_TELEMETRY;

EFI_STATUS
AgentUiInit (
  IN CONST AGENT_CONFIG  *Config
  );

VOID
AgentUiShutdown (
  VOID
  );

VOID
AgentUiRefreshPointers (
  VOID
  );

VOID
AgentUiSetTelemetry (
  IN CONST AGENT_TELEMETRY  *Telemetry
  );

VOID
AgentUiSetSessions (
  IN CONST AGENT_SESSION_SLOT_INFO  *Slots,
  IN UINTN                          SlotCount,
  IN UINTN                          ActiveSlot,
  IN CONST CHAR8                    *ActiveTitle OPTIONAL
  );

VOID
AgentUiUpdateNetworkTelemetry (
  IN CONST CHAR8  *Ipv4Addr OPTIONAL,
  IN BOOLEAN      LinkUp
  );

VOID
AgentUiUpdateConfig (
  IN CONST AGENT_CONFIG  *Config
  );

VOID
AgentUiSetStatus (
  IN CONST CHAR8  *StatusText,
  IN BOOLEAN      IsBusy
  );

VOID
AgentUiSetActiveTool (
  IN CONST CHAR8  *ToolName OPTIONAL
  );

VOID
AgentUiAppendMessage (
  IN AGENT_MSG_ROLE  Role,
  IN CONST CHAR8     *Title,
  IN CONST CHAR8     *Text
  );

VOID
AgentUiUpdateLastMessage (
  IN AGENT_MSG_ROLE  Role,
  IN CONST CHAR8     *Title,
  IN CONST CHAR8     *Text
  );

VOID
AgentUiCollapseLastByRole (
  IN AGENT_MSG_ROLE  Role,
  IN UINTN           MinLines
  );

BOOLEAN
AgentUiIsLastRoleCollapsed (
  IN AGENT_MSG_ROLE  Role
  );

VOID
AgentUiSearchMessages (
  IN  CONST CHAR8   *Keyword OPTIONAL,
  OUT AGENT_STRBUF  *OutSummary OPTIONAL
  );

VOID
AgentUiClearMessages (
  VOID
  );

VOID
AgentUiRender (
  VOID
  );

EFI_STATUS
AgentUiReadLine (
  OUT CHAR8    *OutBuffer,
  IN  UINTN    BufferSize,
  OUT BOOLEAN  *QuitRequested
  );

BOOLEAN
AgentUiConfirmAction (
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *SafetyLabel,
  IN CONST CHAR8  *DetailText
  );

typedef enum {
  UI_SESSION_CANCEL = 0,
  UI_SESSION_RESTORE,
  UI_SESSION_DELETE,
  UI_SESSION_DELETE_ALL
} AGENT_UI_SESSION_ACTION;

AGENT_UI_SESSION_ACTION
AgentUiSelectSession (
  IN  CONST AGENT_SESSION_SLOT_INFO  *Slots,
  IN  UINTN                          SlotCount,
  IN  UINTN                          ActiveSlot,
  IN  UINTN                          DefaultSelectedIdx,
  OUT UINTN                          *OutSelectedSlot
  );

BOOLEAN
EFIAPI
AgentUiPollCancel (
  IN VOID  *Context
  );

EFI_STATUS
AgentUiExportChatMarkdown (
  IN CONST CHAR16  *Path
  );

VOID
AgentUiSetRawMode (
  IN BOOLEAN  RawMode
  );

BOOLEAN
AgentUiGetRawMode (
  VOID
  );

VOID
AgentFormatToolResultPretty (
  IN  CONST CHAR8   *ToolName,
  IN  CONST CHAR8   *RawJson,
  OUT AGENT_STRBUF  *Out
  );

VOID
AgentFormatToolArgsPretty (
  IN  CONST CHAR8   *ArgsJson,
  OUT AGENT_STRBUF  *Out
  );

VOID
AgentUiSetDarkTheme (
  IN BOOLEAN  DarkMode
  );

BOOLEAN
AgentUiGetDarkTheme (
  VOID
  );

BOOLEAN
AgentUiSetLanguage (
  IN CONST CHAR8  *LangCode
  );

CONST CHAR8 *
AgentUiGetLanguage (
  VOID
  );

VOID
AgentUiSetAutoApprove (
  IN BOOLEAN  AutoApprove
  );

BOOLEAN
AgentUiGetAutoApprove (
  VOID
  );

VOID
AgentUiSetBusyPump (
  IN BOOLEAN  Enable
  );

VOID
AgentUiFormatDisplayInfo (
  OUT AGENT_STRBUF  *Out
  );

EFI_STATUS
AgentUiHandleDisplayCmd (
  IN  CONST CHAR8   *Args,
  OUT AGENT_STRBUF  *Out
  );
