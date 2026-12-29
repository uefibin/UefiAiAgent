/** @file
  Internal declarations for UefiMcpDxe headless resident MCP daemon.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentJson.h"
#include "AgentTools.h"
#include "AgentPolicy.h"

#define MCP_CONFIG_PATH         L"\\EFI\\AiAgent\\mcp.ini"
#define MCP_DEFAULT_PORT        9527U
#define MCP_VERSION_STR         "1.0"
#define MCP_CONSOLE_RING_BYTES  32768U
#define MCP_KEY_QUEUE_MAX       256U
#define MCP_RX_MAX_BYTES        (256U * 1024U)
#define MCP_TX_CHUNK_BYTES      16384U

typedef struct {
  UINT16   Port;
  BOOLEAN  ReadOnlyMode;
  BOOLEAN  AutoConnectNet;
  CHAR8    AuthToken[128];
} MCP_CONFIG;

// Hooks & Setup/Shell diagnostic tools (McpDiagTools.c)
VOID
McpHooksInstall (
  VOID
  );

VOID
McpHooksUninstall (
  VOID
  );

BOOLEAN
McpHasInjectedKeys (
  VOID
  );

EFI_EVENT
McpGetConInExWaitEvent (
  VOID
  );

UINTN
McpDiagToolsCount (
  VOID
  );

CONST AGENT_TOOL_DEF *
McpDiagToolsGet (
  IN UINTN  Index
  );

CONST AGENT_TOOL_DEF *
McpDiagToolsFind (
  IN CONST CHAR8  *Name
  );

// Non-blocking TCP4 NDJSON JSON-RPC 2.0 server (McpTcpServer.c)
EFI_STATUS
McpTcpInit (
  IN CONST MCP_CONFIG  *Config,
  IN EFI_EVENT         WakeAppEvent
  );

VOID
McpTcpShutdown (
  VOID
  );

VOID
McpTcpPollCallback (
  VOID
  );

BOOLEAN
McpTcpHasPendingRequest (
  VOID
  );

VOID
McpTcpProcessPendingAtAppTpl (
  VOID
  );

BOOLEAN
McpTcpGetListenInfo (
  OUT CHAR8    *IpOut,
  IN  UINTN    IpOutSize,
  OUT BOOLEAN  *Listening
  );
