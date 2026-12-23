/** @file
  Per-tool fine-grained policy engine, mutation audit log with rollback,
  and persistent plan/checklist helper for UEFI AI Agent.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentConfig.h"
#include "AgentTools.h"

#define AGENT_AUDIT_LOG_PATH       L"\\EFI\\AiAgent\\audit.log"
#define AGENT_MEMORY_PATH          L"\\EFI\\AiAgent\\memory.md"
#define AGENT_RULES_PATH           L"\\EFI\\AiAgent\\rules.md"
#define AGENT_SKILLS_DIR           L"\\EFI\\AiAgent\\skills"
#define AGENT_NVRAM_BACKUP_DIR     L"\\EFI\\AiAgent\\backups"
#define AGENT_PLAN_MAX_ITEMS       16U

typedef enum {
  AGENT_POLICY_DEFAULT = 0,
  AGENT_POLICY_ALLOW,
  AGENT_POLICY_ASK,
  AGENT_POLICY_DENY
} AGENT_POLICY_RULE;

typedef enum {
  AGENT_DECISION_ALLOW = 0,
  AGENT_DECISION_ASK,
  AGENT_DECISION_DENY
} AGENT_POLICY_DECISION;

typedef enum {
  AGENT_PLAN_PENDING = 0,
  AGENT_PLAN_IN_PROGRESS,
  AGENT_PLAN_DONE,
  AGENT_PLAN_FAILED
} AGENT_PLAN_STATUS;

typedef struct {
  CHAR8              Title[96];
  AGENT_PLAN_STATUS  Status;
} AGENT_PLAN_ITEM;

VOID
AgentPolicyInitFromConfig (
  IN CONST AGENT_CONFIG  *Config
  );

EFI_STATUS
AgentPolicySetRule (
  IN CONST CHAR8        *ToolName,
  IN AGENT_POLICY_RULE  Rule
  );

VOID
AgentPolicyReset (
  IN CONST AGENT_CONFIG  *Config OPTIONAL
  );

BOOLEAN
AgentPolicyGetReadOnlyMode (
  VOID
  );

VOID
AgentPolicySetReadOnlyMode (
  IN BOOLEAN  ReadOnly
  );

AGENT_POLICY_DECISION
AgentPolicyEvaluate (
  IN  CONST AGENT_CONFIG    *Config,
  IN  BOOLEAN               AutoApprove,
  IN  CONST AGENT_TOOL_DEF  *ToolDef,
  IN  CONST CHAR8           *ArgsJson OPTIONAL,
  OUT CHAR8                 *OutReason OPTIONAL,
  IN  UINTN                 OutReasonSize
  );

VOID
AgentPolicyFormat (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_STRBUF        *OutBuf
  );

VOID
AgentAuditRecordMemWrite (
  IN UINT64   Addr,
  IN UINT32   WidthBits,
  IN UINT64   OldVal,
  IN UINT64   NewVal,
  IN BOOLEAN  OldValid,
  IN BOOLEAN  Success
  );

VOID
AgentAuditRecordMsrWrite (
  IN UINT32   Msr,
  IN UINT64   OldVal,
  IN UINT64   NewVal,
  IN BOOLEAN  OldValid,
  IN BOOLEAN  Success
  );

VOID
AgentAuditRecordPciWrite (
  IN UINT16   Seg,
  IN UINT8    Bus,
  IN UINT8    Dev,
  IN UINT8    Func,
  IN UINT32   Offset,
  IN UINT32   WidthBits,
  IN UINT32   OldVal,
  IN UINT32   NewVal,
  IN BOOLEAN  OldValid,
  IN BOOLEAN  Success
  );

VOID
AgentAuditRecordNvramWrite (
  IN CONST CHAR8     *ToolName,
  IN CONST CHAR16    *VarName,
  IN CONST EFI_GUID  *Guid,
  IN BOOLEAN         Existed,
  IN UINT32          OldAttr,
  IN CONST UINT8     *OldData OPTIONAL,
  IN UINTN           OldSize,
  IN UINTN           NewSize,
  IN BOOLEAN         Success
  );

VOID
AgentAuditRecordFsWrite (
  IN CONST CHAR16  *Path,
  IN BOOLEAN       Existed,
  IN CONST UINT8   *OldData OPTIONAL,
  IN UINTN         OldSize,
  IN UINTN         NewSize,
  IN BOOLEAN       Success
  );

VOID
AgentAuditRecordGeneric (
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *Detail,
  IN BOOLEAN      Success
  );

VOID
AgentAuditFormatList (
  IN  UINTN         MaxItems,
  OUT AGENT_STRBUF  *OutBuf
  );

EFI_STATUS
AgentAuditRollback (
  IN  UINT32        EntryId,
  OUT AGENT_STRBUF  *OutReport
  );

BOOLEAN
AgentAuditGetLatestRollbackInfo (
  OUT UINT32  *OutId,
  OUT CHAR8   *OutSummary OPTIONAL,
  IN  UINTN   OutSummarySize
  );

VOID
AgentAuditShutdown (
  VOID
  );

VOID
AgentPlanClear (
  VOID
  );

UINTN
AgentPlanCount (
  VOID
  );

EFI_STATUS
AgentPlanAdd (
  IN CONST CHAR8        *Title,
  IN AGENT_PLAN_STATUS  Status
  );

EFI_STATUS
AgentPlanSetStatus (
  IN UINTN              IndexOneBased,
  IN AGENT_PLAN_STATUS  Status
  );

VOID
AgentPlanFormat (
  OUT AGENT_STRBUF  *OutBuf
  );

VOID
AgentPlanFormatJson (
  OUT AGENT_STRBUF  *OutBuf
  );
