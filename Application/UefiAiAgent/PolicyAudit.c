/** @file
  Per-tool fine-grained policy engine, mutation audit log with rollback,
  and persistent plan/checklist storage for UEFI AI Agent.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentPolicy.h"
#include "AgentSafeHw.h"
#include <Protocol/PciIo.h>

#define AGENT_MAX_POLICY_RULES    48U
#define AGENT_MAX_AUDIT_ENTRIES   32U
#define AGENT_AUDIT_LOG_MAX_BYTES (128U * 1024U)
#define AGENT_AUDIT_NV_SNAP_MAX   (16U * 1024U)
#define AGENT_AUDIT_FS_SNAP_MAX   (64U * 1024U)

typedef struct {
  CHAR8              Name[32];
  AGENT_POLICY_RULE  Rule;
} POLICY_RULE_ENTRY;

typedef enum {
  ROLLBACK_NONE = 0,
  ROLLBACK_MEM,
  ROLLBACK_MSR,
  ROLLBACK_PCI_CFG,
  ROLLBACK_NVRAM,
  ROLLBACK_FS
} AUDIT_ROLLBACK_KIND;

typedef struct {
  UINT32               Id;
  EFI_TIME             Timestamp;
  CHAR8                ToolName[32];
  CHAR8                Summary[192];
  BOOLEAN              Success;
  BOOLEAN              RolledBack;
  AUDIT_ROLLBACK_KIND  Kind;
  // MEM
  UINT64               MemAddr;
  UINT32               WidthBits;
  UINT64               OldVal64;
  // MSR
  UINT32               MsrIdx;
  // PCI
  UINT16               PciSeg;
  UINT8                PciBus;
  UINT8                PciDev;
  UINT8                PciFunc;
  UINT32               PciOffset;
  UINT32               PciOldVal;
  // NVRAM
  CHAR16               VarName[64];
  EFI_GUID             VarGuid;
  UINT32               VarOldAttr;
  // FS
  CHAR16               FsPath[128];
  // Shared snapshot data (NVRAM / FS)
  BOOLEAN              Existed;
  UINT8                *OldData;
  UINTN                OldSize;
} AUDIT_ENTRY;

STATIC POLICY_RULE_ENTRY  mPolicyRules[AGENT_MAX_POLICY_RULES];
STATIC UINTN              mPolicyRuleCount = 0;
STATIC BOOLEAN            mPolicyReadOnly  = FALSE;

STATIC AUDIT_ENTRY        mAuditEntries[AGENT_MAX_AUDIT_ENTRIES];
STATIC UINTN              mAuditWritePos = 0;
STATIC UINTN              mAuditCount    = 0;
STATIC UINT32             mAuditNextId   = 1;

STATIC AGENT_PLAN_ITEM    mPlanItems[AGENT_PLAN_MAX_ITEMS];
STATIC UINTN              mPlanCount = 0;

STATIC
VOID
CopyAsciiTruncP (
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

  Len = AsciiStrLen (Src);
  if (Len >= DstSize) {
    Len = DstSize - 1;
  }

  if (Len > 0) {
    CopyMem (Dst, Src, Len);
  }

  Dst[Len] = '\0';
}

STATIC
VOID
AddPolicyListFromCsv (
  IN CONST CHAR8        *Csv,
  IN AGENT_POLICY_RULE  Rule
  )
{
  CHAR8  *Copy;
  CHAR8  *P;

  if ((Csv == NULL) || (*Csv == '\0')) {
    return;
  }

  Copy = AgentAsciiStrDup (Csv);
  if (Copy == NULL) {
    return;
  }

  P = Copy;
  while ((P != NULL) && (*P != '\0')) {
    CHAR8  *Sep = P;
    CHAR8  *Item;

    while ((*Sep != '\0') && (*Sep != ',') && (*Sep != ';')) {
      Sep++;
    }

    if (*Sep != '\0') {
      *Sep = '\0';
      Sep++;
    } else {
      Sep = NULL;
    }

    Item = AgentTrimAscii (P);
    if (*Item != '\0') {
      AgentPolicySetRule (Item, Rule);
    }

    P = Sep;
  }

  FreePool (Copy);
}

EFI_STATUS
AgentPolicySetRule (
  IN CONST CHAR8        *ToolName,
  IN AGENT_POLICY_RULE  Rule
  )
{
  UINTN  Idx;

  if ((ToolName == NULL) || (*ToolName == '\0')) {
    return EFI_INVALID_PARAMETER;
  }

  for (Idx = 0; Idx < mPolicyRuleCount; Idx++) {
    if (AgentAsciiStriCmp (mPolicyRules[Idx].Name, ToolName) == 0) {
      mPolicyRules[Idx].Rule = Rule;
      return EFI_SUCCESS;
    }
  }

  if (Rule == AGENT_POLICY_DEFAULT) {
    return EFI_SUCCESS;
  }

  if (mPolicyRuleCount >= AGENT_MAX_POLICY_RULES) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyAsciiTruncP (mPolicyRules[mPolicyRuleCount].Name, sizeof (mPolicyRules[mPolicyRuleCount].Name), ToolName);
  mPolicyRules[mPolicyRuleCount].Rule = Rule;
  mPolicyRuleCount++;
  return EFI_SUCCESS;
}

STATIC
AGENT_POLICY_RULE
LookupPolicyRule (
  IN CONST CHAR8  *Name
  )
{
  UINTN  Idx;

  if ((Name == NULL) || (*Name == '\0')) {
    return AGENT_POLICY_DEFAULT;
  }

  for (Idx = 0; Idx < mPolicyRuleCount; Idx++) {
    if (AgentAsciiStriCmp (mPolicyRules[Idx].Name, Name) == 0) {
      return mPolicyRules[Idx].Rule;
    }
  }

  return AGENT_POLICY_DEFAULT;
}

VOID
AgentPolicyInitFromConfig (
  IN CONST AGENT_CONFIG  *Config
  )
{
  mPolicyRuleCount = 0;
  mPolicyReadOnly  = FALSE;
  ZeroMem (mPolicyRules, sizeof (mPolicyRules));
  if (Config == NULL) {
    return;
  }

  mPolicyReadOnly = Config->ReadOnlyMode;
  AddPolicyListFromCsv (Config->AllowTools, AGENT_POLICY_ALLOW);
  AddPolicyListFromCsv (Config->AskTools, AGENT_POLICY_ASK);
  AddPolicyListFromCsv (Config->DenyTools, AGENT_POLICY_DENY);
}

VOID
AgentPolicyReset (
  IN CONST AGENT_CONFIG  *Config OPTIONAL
  )
{
  if (Config != NULL) {
    AgentPolicyInitFromConfig (Config);
  } else {
    mPolicyRuleCount = 0;
    mPolicyReadOnly  = FALSE;
    ZeroMem (mPolicyRules, sizeof (mPolicyRules));
  }
}

BOOLEAN
AgentPolicyGetReadOnlyMode (
  VOID
  )
{
  return mPolicyReadOnly;
}

VOID
AgentPolicySetReadOnlyMode (
  IN BOOLEAN  ReadOnly
  )
{
  mPolicyReadOnly = ReadOnly;
}

STATIC
BOOLEAN
ExtractLuaReadOnlyFromArgsJson (
  IN CONST CHAR8  *ArgsJson
  )
{
  JSON_VALUE  *Root = NULL;
  BOOLEAN     Ro    = FALSE;

  if ((ArgsJson == NULL) || (*ArgsJson == '\0')) {
    return FALSE;
  }

  if (EFI_ERROR (JsonParse (ArgsJson, AsciiStrLen (ArgsJson), &Root)) || (Root == NULL)) {
    return FALSE;
  }

  JsonGetBool (JsonGetObjectField (Root, "read_only"), &Ro);
  JsonFree (Root);
  return Ro;
}

STATIC
BOOLEAN
ExtractCCompileIsPureCheck (
  IN CONST CHAR8  *ArgsJson
  )
{
  JSON_VALUE   *Root   = NULL;
  BOOLEAN      RunFlag = FALSE;
  CONST CHAR8  *OutP;
  BOOLEAN      Pure    = FALSE;

  if ((ArgsJson == NULL) || (*ArgsJson == '\0')) {
    return FALSE;
  }

  if (EFI_ERROR (JsonParse (ArgsJson, AsciiStrLen (ArgsJson), &Root)) || (Root == NULL)) {
    return FALSE;
  }

  JsonGetBool (JsonGetObjectField (Root, "run"), &RunFlag);
  OutP = JsonGetString (JsonGetObjectField (Root, "output_path"));
  if (!RunFlag && ((OutP == NULL) || (*OutP == '\0'))) {
    Pure = TRUE;
  }

  JsonFree (Root);
  return Pure;
}

AGENT_POLICY_DECISION
AgentPolicyEvaluate (
  IN  CONST AGENT_CONFIG    *Config,
  IN  BOOLEAN               AutoApprove,
  IN  CONST AGENT_TOOL_DEF  *ToolDef,
  IN  CONST CHAR8           *ArgsJson OPTIONAL,
  OUT CHAR8                 *OutReason OPTIONAL,
  IN  UINTN                 OutReasonSize
  )
{
  AGENT_POLICY_RULE  Rule;

  if ((OutReason != NULL) && (OutReasonSize > 0)) {
    OutReason[0] = '\0';
  }

  if (ToolDef == NULL) {
    return AGENT_DECISION_DENY;
  }

  Rule = LookupPolicyRule (ToolDef->Name);
  if (Rule == AGENT_POLICY_DENY) {
    if ((OutReason != NULL) && (OutReasonSize > 0)) {
      AsciiSPrint (OutReason, OutReasonSize, "Denied by policy rule for '%a'", ToolDef->Name);
    }

    return AGENT_DECISION_DENY;
  }

  if ((Config != NULL) && Config->ReadOnlyMode && (ToolDef->Safety != TOOL_SAFE_READONLY)) {
    if ((AgentAsciiStriCmp (ToolDef->Name, "lua_exec") == 0) &&
        ExtractLuaReadOnlyFromArgsJson (ArgsJson))
    {
      return AGENT_DECISION_ALLOW;
    }

    if ((AgentAsciiStriCmp (ToolDef->Name, "c_compile") == 0) &&
        ExtractCCompileIsPureCheck (ArgsJson))
    {
      return AGENT_DECISION_ALLOW;
    }

    if ((OutReason != NULL) && (OutReasonSize > 0)) {
      AsciiSPrint (
        OutReason,
        OutReasonSize,
        (AgentAsciiStriCmp (ToolDef->Name, "lua_exec") == 0)
          ? "Blocked by read_only policy (set read_only=true for read-only Lua)"
          : "Blocked by read_only policy"
        );
    }

    return AGENT_DECISION_DENY;
  }

  if (Rule == AGENT_POLICY_ASK) {
    if ((OutReason != NULL) && (OutReasonSize > 0)) {
      AsciiSPrint (OutReason, OutReasonSize, "Policy requires confirmation for '%a'", ToolDef->Name);
    }

    return AGENT_DECISION_ASK;
  }

  if (ToolDef->Safety == TOOL_SAFE_READONLY) {
    return AGENT_DECISION_ALLOW;
  }

  if (Rule == AGENT_POLICY_ALLOW) {
    return AGENT_DECISION_ALLOW;
  }

  if ((AgentAsciiStriCmp (ToolDef->Name, "lua_exec") == 0) &&
      (LookupPolicyRule ("lua_ro") == AGENT_POLICY_ALLOW) &&
      ExtractLuaReadOnlyFromArgsJson (ArgsJson))
  {
    return AGENT_DECISION_ALLOW;
  }

  if (AutoApprove) {
    return AGENT_DECISION_ALLOW;
  }

  return AGENT_DECISION_ASK;
}

VOID
AgentPolicyFormat (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_STRBUF        *OutBuf
  )
{
  UINTN    Idx;
  BOOLEAN  Any = FALSE;

  if (OutBuf == NULL) {
    return;
  }

  AgentStrBufAppendFmt (
    OutBuf,
    "ReadOnlyMode : %a\nAutoApprove  : %a\nPer-Tool Policy Rules (%u):\n",
    ((Config != NULL) && Config->ReadOnlyMode) ? "ON" : "OFF",
    ((Config != NULL) && Config->AutoApprove) ? "ON" : "OFF",
    (UINT32)mPolicyRuleCount
    );

  for (Idx = 0; Idx < mPolicyRuleCount; Idx++) {
    CONST CHAR8  *RS = "DEFAULT";
    if (mPolicyRules[Idx].Rule == AGENT_POLICY_ALLOW) {
      RS = "ALLOW";
    } else if (mPolicyRules[Idx].Rule == AGENT_POLICY_ASK) {
      RS = "ASK";
    } else if (mPolicyRules[Idx].Rule == AGENT_POLICY_DENY) {
      RS = "DENY";
    }

    if (mPolicyRules[Idx].Rule != AGENT_POLICY_DEFAULT) {
      AgentStrBufAppendFmt (OutBuf, "  %-16a : %a\n", mPolicyRules[Idx].Name, RS);
      Any = TRUE;
    }
  }

  if (!Any) {
    AgentStrBufAppend (OutBuf, "  (none -- using global safety defaults)\n");
  }

  AgentStrBufAppend (OutBuf, "Usage: /policy [show | allow <tool|lua_ro> | ask <tool> | deny <tool> | reset]");
}

STATIC
VOID
FreeAuditEntryData (
  IN OUT AUDIT_ENTRY  *Entry
  )
{
  if ((Entry != NULL) && (Entry->OldData != NULL)) {
    FreePool (Entry->OldData);
    Entry->OldData = NULL;
    Entry->OldSize = 0;
  }
}

STATIC
VOID
AppendAuditLogToEsp (
  IN CONST AUDIT_ENTRY  *Entry
  )
{
  VOID          *OldBuf = NULL;
  UINTN         OldLen  = 0;
  CHAR8         Line[320];
  UINTN         LineLen;
  AGENT_STRBUF  Buf;

  if (Entry == NULL) {
    return;
  }

  AsciiSPrint (
    Line,
    sizeof (Line),
    "[#%u] %04u-%02u-%02u %02u:%02u:%02u | %a | %a | %a\r\n",
    Entry->Id,
    (UINT32)Entry->Timestamp.Year,
    (UINT32)Entry->Timestamp.Month,
    (UINT32)Entry->Timestamp.Day,
    (UINT32)Entry->Timestamp.Hour,
    (UINT32)Entry->Timestamp.Minute,
    (UINT32)Entry->Timestamp.Second,
    Entry->ToolName,
    Entry->Success ? "OK" : "FAIL",
    Entry->Summary
    );
  LineLen = AsciiStrLen (Line);

  (VOID)AgentReadFileFromEsp (AGENT_AUDIT_LOG_PATH, AGENT_AUDIT_LOG_MAX_BYTES, &OldBuf, &OldLen);
  if (EFI_ERROR (AgentStrBufInit (&Buf, OldLen + LineLen + 64U))) {
    if (OldBuf != NULL) {
      FreePool (OldBuf);
    }

    return;
  }

  if ((OldBuf != NULL) && (OldLen > 0)) {
    CONST CHAR8  *KeepPtr = (CONST CHAR8 *)OldBuf;
    UINTN        KeepLen  = OldLen;
    if (KeepLen + LineLen > AGENT_AUDIT_LOG_MAX_BYTES) {
      UINTN  Trim = (KeepLen + LineLen) - (AGENT_AUDIT_LOG_MAX_BYTES / 2U);
      if (Trim < KeepLen) {
        KeepPtr += Trim;
        KeepLen -= Trim;
      } else {
        KeepLen = 0;
      }
    }

    if (KeepLen > 0) {
      AgentStrBufAppendLen (&Buf, KeepPtr, KeepLen);
    }
  }

  if (OldBuf != NULL) {
    FreePool (OldBuf);
  }

  AgentStrBufAppendLen (&Buf, Line, LineLen);
  (VOID)AgentWriteFileToEsp (AGENT_AUDIT_LOG_PATH, Buf.Data, Buf.Length);
  AgentStrBufFree (&Buf);
}

STATIC
AUDIT_ENTRY *
AllocNextAuditEntry (
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *Summary,
  IN BOOLEAN      Success
  )
{
  AUDIT_ENTRY  *E = &mAuditEntries[mAuditWritePos];

  FreeAuditEntryData (E);
  ZeroMem (E, sizeof (*E));
  E->Id      = mAuditNextId++;
  E->Success = Success;
  gRT->GetTime (&E->Timestamp, NULL);
  CopyAsciiTruncP (E->ToolName, sizeof (E->ToolName), ToolName);
  CopyAsciiTruncP (E->Summary, sizeof (E->Summary), Summary);

  mAuditWritePos = (mAuditWritePos + 1U) % AGENT_MAX_AUDIT_ENTRIES;
  if (mAuditCount < AGENT_MAX_AUDIT_ENTRIES) {
    mAuditCount++;
  }

  return E;
}

VOID
AgentAuditRecordMemWrite (
  IN UINT64   Addr,
  IN UINT32   WidthBits,
  IN UINT64   OldVal,
  IN UINT64   NewVal,
  IN BOOLEAN  OldValid,
  IN BOOLEAN  Success
  )
{
  CHAR8        Sum[192];
  AUDIT_ENTRY  *E;

  if (OldValid) {
    AsciiSPrint (Sum, sizeof (Sum), "addr=0x%lx w=%u old=0x%lx -> new=0x%lx", Addr, WidthBits, OldVal, NewVal);
  } else {
    AsciiSPrint (Sum, sizeof (Sum), "addr=0x%lx w=%u old=<unreadable> -> new=0x%lx", Addr, WidthBits, NewVal);
  }

  E = AllocNextAuditEntry ("mem_write", Sum, Success);
  if (Success && OldValid) {
    E->Kind      = ROLLBACK_MEM;
    E->MemAddr   = Addr;
    E->WidthBits = WidthBits;
    E->OldVal64  = OldVal;
  }

  AppendAuditLogToEsp (E);
}

VOID
AgentAuditRecordMsrWrite (
  IN UINT32   Msr,
  IN UINT64   OldVal,
  IN UINT64   NewVal,
  IN BOOLEAN  OldValid,
  IN BOOLEAN  Success
  )
{
  CHAR8        Sum[192];
  AUDIT_ENTRY  *E;

  if (OldValid) {
    AsciiSPrint (Sum, sizeof (Sum), "msr=0x%x old=0x%lx -> new=0x%lx", Msr, OldVal, NewVal);
  } else {
    AsciiSPrint (Sum, sizeof (Sum), "msr=0x%x old=<unreadable> -> new=0x%lx", Msr, NewVal);
  }

  E = AllocNextAuditEntry ("msr_write", Sum, Success);
  if (Success && OldValid) {
    E->Kind     = ROLLBACK_MSR;
    E->MsrIdx   = Msr;
    E->OldVal64 = OldVal;
  }

  AppendAuditLogToEsp (E);
}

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
  )
{
  CHAR8        Sum[192];
  AUDIT_ENTRY  *E;

  AsciiSPrint (
    Sum,
    sizeof (Sum),
    "bdf=%04x:%02x:%02x.%x off=0x%x w=%u old=0x%x -> new=0x%x",
    (UINT32)Seg, (UINT32)Bus, (UINT32)Dev, (UINT32)Func,
    Offset, WidthBits, OldVal, NewVal
    );
  E = AllocNextAuditEntry ("pci_cfg_write", Sum, Success);
  if (Success && OldValid) {
    E->Kind      = ROLLBACK_PCI_CFG;
    E->PciSeg    = Seg;
    E->PciBus    = Bus;
    E->PciDev    = Dev;
    E->PciFunc   = Func;
    E->PciOffset = Offset;
    E->WidthBits = WidthBits;
    E->PciOldVal = OldVal;
  }

  AppendAuditLogToEsp (E);
}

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
  )
{
  CHAR8        *NameUtf8 = NULL;
  CHAR8        Sum[192];
  AUDIT_ENTRY  *E;

  if (VarName != NULL) {
    (VOID)AgentUcs2ToUtf8 (VarName, &NameUtf8);
  }

  AsciiSPrint (
    Sum,
    sizeof (Sum),
    "var=%a existed=%u old=%uB -> new=%uB",
    (NameUtf8 != NULL) ? NameUtf8 : "?",
    Existed ? 1U : 0U,
    (UINT32)OldSize,
    (UINT32)NewSize
    );
  if (NameUtf8 != NULL) {
    FreePool (NameUtf8);
  }

  E = AllocNextAuditEntry ((ToolName != NULL) ? ToolName : "nvram_set", Sum, Success);
  if (Success && (VarName != NULL) && (Guid != NULL) && (OldSize <= AGENT_AUDIT_NV_SNAP_MAX)) {
    StrnCpyS (E->VarName, sizeof (E->VarName) / sizeof (CHAR16), VarName, (sizeof (E->VarName) / sizeof (CHAR16)) - 1);
    CopyMem (&E->VarGuid, Guid, sizeof (EFI_GUID));
    E->VarOldAttr = OldAttr;
    E->Existed    = Existed;
    E->Kind       = ROLLBACK_NVRAM;
    if (Existed && (OldData != NULL) && (OldSize > 0)) {
      E->OldData = AllocateZeroPool (OldSize);
      if (E->OldData != NULL) {
        CopyMem (E->OldData, OldData, OldSize);
        E->OldSize = OldSize;
      } else {
        E->Kind = ROLLBACK_NONE;
      }
    }
  }

  AppendAuditLogToEsp (E);
}

VOID
AgentAuditRecordFsWrite (
  IN CONST CHAR16  *Path,
  IN BOOLEAN       Existed,
  IN CONST UINT8   *OldData OPTIONAL,
  IN UINTN         OldSize,
  IN UINTN         NewSize,
  IN BOOLEAN       Success
  )
{
  CHAR8        *PathUtf8 = NULL;
  CHAR8        Sum[192];
  AUDIT_ENTRY  *E;

  if (Path != NULL) {
    (VOID)AgentUcs2ToUtf8 (Path, &PathUtf8);
  }

  AsciiSPrint (
    Sum,
    sizeof (Sum),
    "path=%a existed=%u old=%uB -> new=%uB",
    (PathUtf8 != NULL) ? PathUtf8 : "?",
    Existed ? 1U : 0U,
    (UINT32)OldSize,
    (UINT32)NewSize
    );
  if (PathUtf8 != NULL) {
    FreePool (PathUtf8);
  }

  E = AllocNextAuditEntry ("fs_write", Sum, Success);
  if (Success && (Path != NULL) && (OldSize <= AGENT_AUDIT_FS_SNAP_MAX) && Existed && (OldData != NULL)) {
    StrnCpyS (E->FsPath, sizeof (E->FsPath) / sizeof (CHAR16), Path, (sizeof (E->FsPath) / sizeof (CHAR16)) - 1);
    E->Existed = TRUE;
    E->Kind    = ROLLBACK_FS;
    if (OldSize > 0) {
      E->OldData = AllocateZeroPool (OldSize);
      if (E->OldData != NULL) {
        CopyMem (E->OldData, OldData, OldSize);
        E->OldSize = OldSize;
      } else {
        E->Kind = ROLLBACK_NONE;
      }
    }
  }

  AppendAuditLogToEsp (E);
}

VOID
AgentAuditRecordGeneric (
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *Detail,
  IN BOOLEAN      Success
  )
{
  AUDIT_ENTRY  *E = AllocNextAuditEntry (
                      (ToolName != NULL) ? ToolName : "tool",
                      (Detail != NULL) ? Detail : "",
                      Success
                      );

  AppendAuditLogToEsp (E);
}

VOID
AgentAuditFormatList (
  IN  UINTN         MaxItems,
  OUT AGENT_STRBUF  *OutBuf
  )
{
  UINTN  Shown = 0;
  UINTN  Step;

  if (OutBuf == NULL) {
    return;
  }

  if (MaxItems == 0) {
    MaxItems = 16;
  }

  if (mAuditCount == 0) {
    AgentStrBufAppend (OutBuf, "No mutation audit entries recorded yet in this session.\nLog file: \\EFI\\AiAgent\\audit.log");
    return;
  }

  AgentStrBufAppendFmt (OutBuf, "Recent Audit Entries (%u total, log: \\EFI\\AiAgent\\audit.log):\n", (UINT32)mAuditCount);
  for (Step = 0; (Step < mAuditCount) && (Shown < MaxItems); Step++) {
    UINTN        Idx = (mAuditWritePos + AGENT_MAX_AUDIT_ENTRIES - 1U - Step) % AGENT_MAX_AUDIT_ENTRIES;
    AUDIT_ENTRY  *E  = &mAuditEntries[Idx];
    CONST CHAR8  *RbTag;

    if (E->RolledBack) {
      RbTag = "ROLLED-BACK";
    } else if (E->Kind != ROLLBACK_NONE) {
      RbTag = "REVERTABLE";
    } else {
      RbTag = "-";
    }

    AgentStrBufAppendFmt (
      OutBuf,
      "  [#%u] %02u:%02u:%02u %-14a %-4a [%-11a] %a\n",
      E->Id,
      (UINT32)E->Timestamp.Hour,
      (UINT32)E->Timestamp.Minute,
      (UINT32)E->Timestamp.Second,
      E->ToolName,
      E->Success ? "OK" : "FAIL",
      RbTag,
      E->Summary
      );
    Shown++;
  }

  AgentStrBufAppend (OutBuf, "Use '/rollback [id|last]' to revert the latest or a specific REVERTABLE entry.");
}

BOOLEAN
AgentAuditGetLatestRollbackInfo (
  OUT UINT32  *OutId,
  OUT CHAR8   *OutSummary OPTIONAL,
  IN  UINTN   OutSummarySize
  )
{
  UINTN  Step;

  for (Step = 0; Step < mAuditCount; Step++) {
    UINTN        Idx = (mAuditWritePos + AGENT_MAX_AUDIT_ENTRIES - 1U - Step) % AGENT_MAX_AUDIT_ENTRIES;
    AUDIT_ENTRY  *E  = &mAuditEntries[Idx];
    if ((E->Kind != ROLLBACK_NONE) && !E->RolledBack) {
      if (OutId != NULL) {
        *OutId = E->Id;
      }

      if ((OutSummary != NULL) && (OutSummarySize > 0)) {
        AsciiSPrint (OutSummary, OutSummarySize, "[#%u] %a: %a", E->Id, E->ToolName, E->Summary);
      }

      return TRUE;
    }
  }

  return FALSE;
}

STATIC
EFI_STATUS
RestorePciCfgValue (
  IN CONST AUDIT_ENTRY  *E
  )
{
  EFI_HANDLE                 *Handles = NULL;
  UINTN                      Count    = 0;
  UINTN                      Idx;
  EFI_STATUS                 Status;
  EFI_PCI_IO_PROTOCOL_WIDTH  W;

  if (E->WidthBits == 8) {
    W = EfiPciIoWidthUint8;
  } else if (E->WidthBits == 16) {
    W = EfiPciIoWidthUint16;
  } else {
    W = EfiPciIoWidthUint32;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return EFI_NOT_FOUND;
  }

  Status = EFI_NOT_FOUND;
  for (Idx = 0; Idx < Count; Idx++) {
    EFI_PCI_IO_PROTOCOL  *PciIo = NULL;
    UINTN                Seg = 0, Bus = 0, Dev = 0, Func = 0;
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) &&
        !EFI_ERROR (PciIo->GetLocation (PciIo, &Seg, &Bus, &Dev, &Func)) &&
        (Seg == E->PciSeg) && (Bus == E->PciBus) && (Dev == E->PciDev) && (Func == E->PciFunc))
    {
      UINT32  Tmp = E->PciOldVal;
      Status = PciIo->Pci.Write (PciIo, W, E->PciOffset, 1, &Tmp);
      break;
    }
  }

  FreePool (Handles);
  return Status;
}

EFI_STATUS
AgentAuditRollback (
  IN  UINT32        EntryId,
  OUT AGENT_STRBUF  *OutReport
  )
{
  AUDIT_ENTRY  *Target = NULL;
  UINTN        Step;
  EFI_STATUS   Status = EFI_NOT_FOUND;
  UINT32       FaultVec = 0;
  UINT64       ErrCode  = 0;
  CHAR8        LogMsg[192];

  for (Step = 0; Step < mAuditCount; Step++) {
    UINTN        Idx = (mAuditWritePos + AGENT_MAX_AUDIT_ENTRIES - 1U - Step) % AGENT_MAX_AUDIT_ENTRIES;
    AUDIT_ENTRY  *E  = &mAuditEntries[Idx];
    if (EntryId == 0) {
      if ((E->Kind != ROLLBACK_NONE) && !E->RolledBack) {
        Target = E;
        break;
      }
    } else if (E->Id == EntryId) {
      Target = E;
      break;
    }
  }

  if (Target == NULL) {
    if (OutReport != NULL) {
      AgentStrBufAppend (OutReport, "No matching revertable audit entry found.");
    }

    return EFI_NOT_FOUND;
  }

  if (Target->RolledBack) {
    if (OutReport != NULL) {
      AgentStrBufAppendFmt (OutReport, "Entry #%u was already rolled back.", Target->Id);
    }

    return EFI_ALREADY_STARTED;
  }

  switch (Target->Kind) {
    case ROLLBACK_MEM:
      if (!AgentSafeMemWrite ((UINTN)Target->MemAddr, Target->WidthBits, Target->OldVal64, &FaultVec, &ErrCode)) {
        Status = EFI_DEVICE_ERROR;
        if (OutReport != NULL) {
          AgentStrBufAppendFmt (OutReport, "Rollback failed: CPU #%a restoring 0x%lx", AgentSafeFaultName (FaultVec), Target->MemAddr);
        }
      } else {
        Status = EFI_SUCCESS;
      }

      break;

    case ROLLBACK_MSR:
      if (!AgentSafeWriteMsr64 (Target->MsrIdx, Target->OldVal64, &FaultVec, &ErrCode)) {
        Status = EFI_DEVICE_ERROR;
        if (OutReport != NULL) {
          AgentStrBufAppendFmt (OutReport, "Rollback failed: CPU #%a restoring MSR 0x%x", AgentSafeFaultName (FaultVec), Target->MsrIdx);
        }
      } else {
        Status = EFI_SUCCESS;
      }

      break;

    case ROLLBACK_PCI_CFG:
      Status = RestorePciCfgValue (Target);
      break;

    case ROLLBACK_NVRAM:
      if (Target->Existed) {
        Status = gRT->SetVariable (Target->VarName, &Target->VarGuid, Target->VarOldAttr, Target->OldSize, Target->OldData);
      } else {
        Status = gRT->SetVariable (Target->VarName, &Target->VarGuid, 0, 0, NULL);
      }

      break;

    case ROLLBACK_FS:
      Status = AgentWriteFileToEsp (Target->FsPath, Target->OldData, Target->OldSize);
      break;

    default:
      Status = EFI_UNSUPPORTED;
      break;
  }

  if (!EFI_ERROR (Status)) {
    Target->RolledBack = TRUE;
    AsciiSPrint (LogMsg, sizeof (LogMsg), "Rolled back [#%u] %a (%a)", Target->Id, Target->ToolName, Target->Summary);
    if (OutReport != NULL) {
      AgentStrBufAppend (OutReport, LogMsg);
    }

    {
      AUDIT_ENTRY  *LogE = AllocNextAuditEntry ("rollback", LogMsg, TRUE);
      AppendAuditLogToEsp (LogE);
    }
  } else if ((OutReport != NULL) && (OutReport->Length == 0)) {
    AgentStrBufAppendFmt (OutReport, "Rollback of [#%u] %a failed: %r", Target->Id, Target->ToolName, Status);
  }

  return Status;
}

VOID
AgentAuditShutdown (
  VOID
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < AGENT_MAX_AUDIT_ENTRIES; Idx++) {
    FreeAuditEntryData (&mAuditEntries[Idx]);
  }
}

VOID
AgentPlanClear (
  VOID
  )
{
  mPlanCount = 0;
  ZeroMem (mPlanItems, sizeof (mPlanItems));
}

UINTN
AgentPlanCount (
  VOID
  )
{
  return mPlanCount;
}

EFI_STATUS
AgentPlanAdd (
  IN CONST CHAR8        *Title,
  IN AGENT_PLAN_STATUS  Status
  )
{
  if ((Title == NULL) || (*Title == '\0')) {
    return EFI_INVALID_PARAMETER;
  }

  if (mPlanCount >= AGENT_PLAN_MAX_ITEMS) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyAsciiTruncP (mPlanItems[mPlanCount].Title, sizeof (mPlanItems[mPlanCount].Title), Title);
  mPlanItems[mPlanCount].Status = Status;
  mPlanCount++;
  return EFI_SUCCESS;
}

EFI_STATUS
AgentPlanSetStatus (
  IN UINTN              IndexOneBased,
  IN AGENT_PLAN_STATUS  Status
  )
{
  if ((IndexOneBased == 0) || (IndexOneBased > mPlanCount)) {
    return EFI_INVALID_PARAMETER;
  }

  mPlanItems[IndexOneBased - 1U].Status = Status;
  return EFI_SUCCESS;
}

STATIC
CONST CHAR8 *
PlanStatusStr (
  IN AGENT_PLAN_STATUS  Status
  )
{
  switch (Status) {
    case AGENT_PLAN_IN_PROGRESS: return "in_progress";
    case AGENT_PLAN_DONE:        return "done";
    case AGENT_PLAN_FAILED:      return "failed";
    default:                     return "pending";
  }
}

STATIC
CONST CHAR8 *
PlanStatusMark (
  IN AGENT_PLAN_STATUS  Status
  )
{
  switch (Status) {
    case AGENT_PLAN_IN_PROGRESS: return "[~]";
    case AGENT_PLAN_DONE:        return "[x]";
    case AGENT_PLAN_FAILED:      return "[!]";
    default:                     return "[ ]";
  }
}

VOID
AgentPlanFormat (
  OUT AGENT_STRBUF  *OutBuf
  )
{
  UINTN  Idx;

  if (OutBuf == NULL) {
    return;
  }

  if (mPlanCount == 0) {
    AgentStrBufAppend (OutBuf, "(no active plan items)");
    return;
  }

  for (Idx = 0; Idx < mPlanCount; Idx++) {
    AgentStrBufAppendFmt (
      OutBuf,
      "%u. %a %a\n",
      (UINT32)(Idx + 1U),
      PlanStatusMark (mPlanItems[Idx].Status),
      mPlanItems[Idx].Title
      );
  }
}

VOID
AgentPlanFormatJson (
  OUT AGENT_STRBUF  *OutBuf
  )
{
  UINTN  Idx;

  if (OutBuf == NULL) {
    return;
  }

  AgentStrBufAppendFmt (OutBuf, "{\"count\":%u,\"items\":[", (UINT32)mPlanCount);
  for (Idx = 0; Idx < mPlanCount; Idx++) {
    if (Idx > 0) {
      AgentStrBufAppendChar (OutBuf, ',');
    }

    AgentStrBufAppendFmt (OutBuf, "{\"index\":%u,\"status\":\"%a\",\"title\":", (UINT32)(Idx + 1U), PlanStatusStr (mPlanItems[Idx].Status));
    JsonEscapeAppend (OutBuf, mPlanItems[Idx].Title);
    AgentStrBufAppendChar (OutBuf, '}');
  }

  AgentStrBufAppend (OutBuf, "]}");
}
