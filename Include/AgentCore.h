/** @file
  Agent ReAct loop, conversation history, safety gate, and slash commands.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentConfig.h"
#include "AgentLlm.h"
#include "AgentUi.h"
#include "AgentSession.h"

#define AGENT_MAX_HISTORY_MESSAGES  256
#define AGENT_LOOP_RING_SIZE        16

typedef struct {
  UINT64   Hash;
  BOOLEAN  HadError;
} AGENT_CALL_RECORD;

typedef struct {
  AGENT_CONFIG       Config;
  LLM_MESSAGE        History[AGENT_MAX_HISTORY_MESSAGES];
  UINTN              HistoryCount;
  BOOLEAN            QuitRequested;
  UINTN              ActiveSessionSlot;
  UINT64             SessionTotalTokens;
  UINT32             CompactCount;
  CHAR8              LastUserPrompt[512];
  CHAR8              CustomSessionTitle[80];
  CHAR8              SessionExportPath[96];
  CHAR8              DefaultSystemPrompt[1024];
  CHAR8              *RulesText;
  CHAR8              *MemoryText;
  CHAR8              SkillNames[16][48];
  UINTN              SkillCount;
  AGENT_CALL_RECORD  RecentCalls[AGENT_LOOP_RING_SIZE];
  UINTN              RecentCallCount;
  UINTN              RecentCallWrite;
} AGENT_CORE_CTX;

EFI_STATUS
AgentCoreInit (
  OUT AGENT_CORE_CTX     *Ctx,
  IN  CONST AGENT_CONFIG *Config
  );

VOID
AgentCoreShutdown (
  IN OUT AGENT_CORE_CTX  *Ctx
  );

VOID
AgentCoreProcessInput (
  IN OUT AGENT_CORE_CTX  *Ctx,
  IN     CONST CHAR8     *UserInput
  );
