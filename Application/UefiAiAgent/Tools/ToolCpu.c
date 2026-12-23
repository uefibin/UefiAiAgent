/** @file
  x86 CPUID and MSR read/write diagnostic tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentSafeHw.h"
#include "AgentPolicy.h"

EFI_STATUS
EFIAPI
ToolExecCpuCpuid (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64  Leaf;
  UINT64  Subleaf;
  UINT32  Eax;
  UINT32  Ebx;
  UINT32  Ecx;
  UINT32  Edx;
  CHAR8   Vendor[13];

  if (!AgentToolGetUint64 (Args, "leaf", &Leaf)) {
    Leaf = 0;
  }

  Subleaf = 0;
  AgentToolGetUint64 (Args, "subleaf", &Subleaf);

  Eax = 0;
  Ebx = 0;
  Ecx = 0;
  Edx = 0;
  AsmCpuidEx ((UINT32)Leaf, (UINT32)Subleaf, &Eax, &Ebx, &Ecx, &Edx);

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"leaf\":\"0x%08x\",\"subleaf\":\"0x%08x\","
    "\"eax\":\"0x%08x\",\"ebx\":\"0x%08x\",\"ecx\":\"0x%08x\",\"edx\":\"0x%08x\"",
    (UINT32)Leaf,
    (UINT32)Subleaf,
    Eax,
    Ebx,
    Ecx,
    Edx
    );

  if (Leaf == 0) {
    CopyMem (Vendor + 0, &Ebx, 4);
    CopyMem (Vendor + 4, &Edx, 4);
    CopyMem (Vendor + 8, &Ecx, 4);
    Vendor[12] = '\0';
    AgentStrBufAppend (ResultJson, ",\"vendor\":");
    JsonEscapeAppend (ResultJson, Vendor);
  }

  AgentStrBufAppendChar (ResultJson, '}');
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecMsrRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64  Msr;
  UINT64  Val;
  UINT32  FaultVec = 0;
  UINT64  ErrCode  = 0;

  if (!AgentToolGetUint64 (Args, "msr", &Msr)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing 'msr' index (e.g. 0x1B or 0x10)\"}");
  }

  // Pre-check Intel HWP MSR range (0x771..0x777) which triggers #GP when HWP is unsupported or disabled.
  if ((Msr >= 0x771ULL) && (Msr <= 0x777ULL)) {
    UINT32  MaxLeaf  = 0;
    UINT32  Eax      = 0;
    UINT32  Ebx      = 0;
    UINT32  Ecx      = 0;
    UINT32  Edx      = 0;
    UINT64  PmEnable = 0;

    AsmCpuid (0, &MaxLeaf, &Ebx, &Ecx, &Edx);
    if (MaxLeaf < 6U) {
      return AgentStrBufAppendFmt (
               ResultJson,
               "{\"msr\":\"0x%08x\",\"error\":\"HWP unsupported (CPUID max leaf=%u < 6); MSR 0x771..0x777 unavailable\"}",
               (UINT32)Msr,
               MaxLeaf
               );
    }

    AsmCpuidEx (6, 0, &Eax, &Ebx, &Ecx, &Edx);
    if ((Eax & BIT7) == 0U) {
      return AgentStrBufAppendFmt (
               ResultJson,
               "{\"msr\":\"0x%08x\",\"error\":\"HWP unsupported (CPUID.06H:EAX[7]=0); MSR 0x771..0x777 unavailable\"}",
               (UINT32)Msr
               );
    }

    if (!AgentSafeReadMsr64 (0x770U, &PmEnable, &FaultVec, &ErrCode) || ((PmEnable & 1ULL) == 0ULL)) {
      return AgentStrBufAppendFmt (
               ResultJson,
               "{\"msr\":\"0x%08x\",\"error\":\"HWP disabled (IA32_PM_ENABLE 0x770[0]=0); MSR 0x771..0x777 unreadable until enabled\"}",
               (UINT32)Msr
               );
    }
  }

  if (!AgentSafeReadMsr64 ((UINT32)Msr, &Val, &FaultVec, &ErrCode)) {
    return AgentStrBufAppendFmt (
             ResultJson,
             "{\"msr\":\"0x%08x\",\"error\":\"CPU exception #%a (vec=%u err=0x%lx): MSR unsupported, disabled, or write-only on this processor\"}",
             (UINT32)Msr,
             AgentSafeFaultName (FaultVec),
             FaultVec,
             ErrCode
             );
  }

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"msr\":\"0x%08x\",\"value\":\"0x%016lx\",\"edx\":\"0x%08x\",\"eax\":\"0x%08x\"}",
           (UINT32)Msr,
           Val,
           (UINT32)(Val >> 32),
           (UINT32)(Val & 0xFFFFFFFFULL)
           );
}

EFI_STATUS
EFIAPI
ToolExecMsrWrite (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64   Msr;
  UINT64   Val;
  UINT64   OldVal   = 0;
  BOOLEAN  OldValid;
  UINT64   ReadBack = 0;
  UINT32   FaultVec = 0;
  UINT64   ErrCode  = 0;
  BOOLEAN  ReadOk;

  if (!AgentToolGetUint64 (Args, "msr", &Msr)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing 'msr' index\"}");
  }

  if (!AgentToolGetUint64 (Args, "value", &Val)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing 64-bit 'value'\"}");
  }

  OldValid = AgentSafeReadMsr64 ((UINT32)Msr, &OldVal, &FaultVec, &ErrCode);
  if (!AgentSafeWriteMsr64 ((UINT32)Msr, Val, &FaultVec, &ErrCode)) {
    AgentAuditRecordMsrWrite ((UINT32)Msr, OldVal, Val, OldValid, FALSE);
    return AgentStrBufAppendFmt (
             ResultJson,
             "{\"msr\":\"0x%08x\",\"error\":\"CPU exception #%a (vec=%u err=0x%lx) writing MSR\"}",
             (UINT32)Msr,
             AgentSafeFaultName (FaultVec),
             FaultVec,
             ErrCode
             );
  }

  AgentAuditRecordMsrWrite ((UINT32)Msr, OldVal, Val, OldValid, TRUE);

  ReadOk = AgentSafeReadMsr64 ((UINT32)Msr, &ReadBack, &FaultVec, &ErrCode);
  if (!ReadOk) {
    return AgentStrBufAppendFmt (
             ResultJson,
             "{\"status\":\"ok\",\"msr\":\"0x%08x\",\"written\":\"0x%016lx\",\"readback\":\"unreadable (#%a)\"}",
             (UINT32)Msr,
             Val,
             AgentSafeFaultName (FaultVec)
             );
  }

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"msr\":\"0x%08x\",\"written\":\"0x%016lx\",\"readback\":\"0x%016lx\"}",
           (UINT32)Msr,
           Val,
           ReadBack
           );
}
