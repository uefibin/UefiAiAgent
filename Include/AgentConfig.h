/** @file
  Configuration structure and INI loader for UEFI AI Agent.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"

#define AGENT_CONFIG_PRIMARY_PATH   L"\\EFI\\AiAgent\\agent.ini"
#define AGENT_CONFIG_FALLBACK_PATH  L"\\agent.ini"
#define AGENT_MAX_MODELS            48

typedef enum {
  AGENT_REASONING_OFF = 0,
  AGENT_REASONING_LOW,
  AGENT_REASONING_MEDIUM,
  AGENT_REASONING_HIGH
} AGENT_REASONING_EFFORT;

typedef struct {
  CHAR8      Provider[24];
  CHAR8      Model[64];
  CHAR8      ApiUrl[256];
  CHAR8      ApiKey[128];
  BOOLEAN    HasTlsOverride;
  BOOLEAN    TlsVerify;
} AGENT_MODEL_PROFILE;

typedef struct {
  CHAR8                ApiUrl[512];
  CHAR8                ApiKey[256];
  CHAR8                Model[128];
  CHAR8                SystemPrompt[1024];
  CHAR16               CaCertPath[256];
  CHAR16               FontPath[256];
  UINT32               TimeoutSec;
  UINT32               MaxSteps;
  UINT32               MaxTokens;
  UINT8                ReasoningEffort;
  CHAR8                Language[16];
  UINT32               ContextMaxKb;
  BOOLEAN              AutoCompact;
  BOOLEAN              StreamEnabled;
  BOOLEAN              DefaultTlsVerify;
  BOOLEAN              TlsVerify;
  BOOLEAN              ReadOnlyMode;
  BOOLEAN              AutoApprove;
  CHAR8                AllowTools[256];
  CHAR8                AskTools[256];
  CHAR8                DenyTools[256];
  BOOLEAN              UseStaticIp;
  BOOLEAN              PreferIpv6;
  CHAR8                HttpProxy[256];
  UINT8                LocalIp[4];
  UINT8                SubnetMask[4];
  UINT8                GatewayIp[4];
  UINT8                DnsIp[4];
  INT32                DisplayMode;
  UINT32               DisplayAspect1000;
  UINT32               DisplayScalePct;
  BOOLEAN              TouchpadNaturalScroll;
  BOOLEAN              LoadedFromFile;
  CHAR16               LoadedPath[128];
  AGENT_MODEL_PROFILE  Models[AGENT_MAX_MODELS];
  UINTN                ModelCount;
  UINTN                ActiveModelIdx;
} AGENT_CONFIG;

VOID
AgentConfigInitDefaults (
  OUT AGENT_CONFIG  *Config
  );

EFI_STATUS
AgentConfigLoad (
  IN OUT AGENT_CONFIG  *Config
  );

BOOLEAN
AgentConfigSelectModel (
  IN OUT AGENT_CONFIG  *Config,
  IN     UINTN         Index
  );

BOOLEAN
AgentConfigSelectModelByName (
  IN OUT AGENT_CONFIG  *Config,
  IN     CONST CHAR8   *Selector
  );

VOID
AgentConfigFormatModels (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_STRBUF        *OutBuf
  );

VOID
AgentConfigFormatSummary (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_STRBUF        *OutBuf
  );

BOOLEAN
AgentParseDisplayAspect1000 (
  IN  CONST CHAR8  *Val,
  OUT UINT32       *OutAr1000
  );

BOOLEAN
AgentParseDisplayScalePct (
  IN  CONST CHAR8  *Val,
  OUT UINT32       *OutScalePct
  );

CONST CHAR8 *
AgentReasoningEffortLabel (
  IN UINT8  Effort
  );

CONST CHAR8 *
AgentReasoningEffortApiValue (
  IN UINT8  Effort
  );

BOOLEAN
AgentParseReasoningEffort (
  IN  CONST CHAR8  *Val,
  OUT UINT8        *OutEffort
  );

BOOLEAN
AgentNormalizeLanguageTag (
  IN  CONST CHAR8  *Val,
  OUT CHAR8        *OutTag,
  IN  UINTN        OutSize
  );
