/** @file
  OpenAI-compatible Chat Completions & Tool-Calling client definitions.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentConfig.h"
#include "AgentHttp.h"

typedef enum {
  LLM_ROLE_SYSTEM = 0,
  LLM_ROLE_USER,
  LLM_ROLE_ASSISTANT,
  LLM_ROLE_TOOL
} LLM_ROLE;

typedef struct {
  CHAR8    *Id;
  CHAR8    *Name;
  CHAR8    *ArgumentsJson;
} LLM_TOOL_CALL;

typedef struct {
  LLM_ROLE       Role;
  CHAR8          *Content;
  CHAR8          *ToolCallId;
  CHAR8          *ToolName;
  LLM_TOOL_CALL  *ToolCalls;
  UINTN          ToolCallCount;
} LLM_MESSAGE;

typedef struct {
  BOOLEAN        Success;
  UINTN          HttpStatus;
  CHAR8          *AssistantText;
  CHAR8          *ReasoningText;
  LLM_TOOL_CALL  *ToolCalls;
  UINTN          ToolCallCount;
  INT64          TotalTokens;
  CHAR8          ErrorMessage[256];
} LLM_CHAT_RESULT;

typedef VOID (EFIAPI *AGENT_LLM_DELTA_CB)(
  IN BOOLEAN      IsReasoning,
  IN CONST CHAR8  *FullTextSoFar,
  IN VOID         *Context
  );

EFI_STATUS
AgentLlmChat (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST LLM_MESSAGE      *History,
  IN  UINTN                  HistoryCount,
  IN  AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN  VOID                   *CbContext OPTIONAL,
  OUT LLM_CHAT_RESULT        *Result
  );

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
  );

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
  );

VOID
AgentLlmFreeMessage (
  IN OUT LLM_MESSAGE  *Msg
  );

VOID
AgentLlmFreeResult (
  IN OUT LLM_CHAT_RESULT  *Result
  );
