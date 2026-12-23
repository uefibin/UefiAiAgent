/** @file
  Temporary IDT copy guard for catching #GP (13) and #PF (14) during hardware
  MSR and physical/MMIO accesses so invalid addresses never freeze UEFI.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentSafeHw.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>

VOID
EFIAPI
AgentSafeGpStub (
  VOID
  );

VOID
EFIAPI
AgentSafePfStub (
  VOID
  );

BOOLEAN
EFIAPI
AsmSafeReadMsr64 (
  IN  UINT32  Msr,
  OUT UINT64  *OutVal
  );

BOOLEAN
EFIAPI
AsmSafeWriteMsr64 (
  IN UINT32  Msr,
  IN UINT64  Val
  );

BOOLEAN
EFIAPI
AsmSafeMemRead (
  IN  UINTN   Addr,
  IN  UINT32  WidthBits,
  OUT UINT64  *OutVal
  );

BOOLEAN
EFIAPI
AsmSafeMemWrite (
  IN UINTN   Addr,
  IN UINT32  WidthBits,
  IN UINT64  Val
  );

UINT32
EFIAPI
AsmSafeGetFaultVector (
  VOID
  );

UINT64
EFIAPI
AsmSafeGetFaultErrCode (
  VOID
  );

typedef struct {
  IA32_IDT_GATE_DESCRIPTOR  *TempIdt;
  IA32_DESCRIPTOR           OrigIdtr;
  IA32_DESCRIPTOR           TempIdtr;
  BOOLEAN                   OrigIntState;
  BOOLEAN                   Active;
} SAFE_IDT_GUARD;

STATIC
VOID
SetIdtGate (
  OUT IA32_IDT_GATE_DESCRIPTOR  *Gate,
  IN  UINT16                    Selector,
  IN  UINTN                     HandlerAddr
  )
{
  ZeroMem (Gate, sizeof (*Gate));
  Gate->Bits.OffsetLow   = (UINT32)(HandlerAddr & 0xFFFFU);
  Gate->Bits.Selector    = Selector;
  Gate->Bits.Reserved_0  = 0;
  Gate->Bits.GateType    = IA32_IDT_GATE_TYPE_INTERRUPT_32;
  Gate->Bits.OffsetHigh  = (UINT32)((HandlerAddr >> 16) & 0xFFFFU);
  Gate->Bits.OffsetUpper = (UINT32)((UINT64)HandlerAddr >> 32);
  Gate->Bits.Reserved_1  = 0;
}

STATIC
BOOLEAN
BeginSafeIdt (
  OUT SAFE_IDT_GUARD  *Guard
  )
{
  UINTN   CopyBytes;
  UINT16  MinLimit;
  UINT16  CsSel;

  if (Guard == NULL) {
    return FALSE;
  }

  ZeroMem (Guard, sizeof (*Guard));
  Guard->TempIdt = AllocateZeroPool (4096);
  if (Guard->TempIdt == NULL) {
    return FALSE;
  }

  Guard->OrigIntState = SaveAndDisableInterrupts ();
  AsmReadIdtr (&Guard->OrigIdtr);

  CopyBytes = (UINTN)Guard->OrigIdtr.Limit + 1U;
  if (CopyBytes > 4096U) {
    CopyBytes = 4096U;
  }

  if ((Guard->OrigIdtr.Base != 0) && (CopyBytes > 0U)) {
    CopyMem (Guard->TempIdt, (CONST VOID *)(UINTN)Guard->OrigIdtr.Base, CopyBytes);
  }

  CsSel = (Guard->TempIdt[13].Bits.Selector != 0) ? (UINT16)Guard->TempIdt[13].Bits.Selector : AsmReadCs ();
  SetIdtGate (&Guard->TempIdt[13], CsSel, (UINTN)AgentSafeGpStub);
  SetIdtGate (&Guard->TempIdt[14], CsSel, (UINTN)AgentSafePfStub);

  MinLimit             = (UINT16)(15U * sizeof (IA32_IDT_GATE_DESCRIPTOR) - 1U);
  Guard->TempIdtr.Base = (UINTN)Guard->TempIdt;
  Guard->TempIdtr.Limit = (Guard->OrigIdtr.Limit > MinLimit) ? Guard->OrigIdtr.Limit : MinLimit;
  if (Guard->TempIdtr.Limit > 4095U) {
    Guard->TempIdtr.Limit = 4095U;
  }

  AsmWriteIdtr (&Guard->TempIdtr);
  Guard->Active = TRUE;
  return TRUE;
}

STATIC
VOID
EndSafeIdt (
  IN OUT SAFE_IDT_GUARD  *Guard,
  IN     BOOLEAN         Ok,
  OUT    UINT32          *OutFaultVec OPTIONAL,
  OUT    UINT64          *OutErrCode  OPTIONAL
  )
{
  UINT32  Vec = 0;
  UINT64  Err = 0;

  if (Guard == NULL) {
    return;
  }

  if (Guard->Active) {
    if (!Ok) {
      Vec = AsmSafeGetFaultVector ();
      Err = AsmSafeGetFaultErrCode ();
    }

    AsmWriteIdtr (&Guard->OrigIdtr);
    SetInterruptState (Guard->OrigIntState);
    Guard->Active = FALSE;
  }

  if (Guard->TempIdt != NULL) {
    FreePool (Guard->TempIdt);
    Guard->TempIdt = NULL;
  }

  if (!Ok) {
    if (OutFaultVec != NULL) {
      *OutFaultVec = Vec;
    }

    if (OutErrCode != NULL) {
      *OutErrCode = Err;
    }
  }
}

BOOLEAN
AgentSafeReadMsr64 (
  IN  UINT32  Msr,
  OUT UINT64  *OutVal,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  )
{
  SAFE_IDT_GUARD  Guard;
  BOOLEAN         Ok;

  if (OutVal == NULL) {
    return FALSE;
  }

  *OutVal = 0;
  if (!BeginSafeIdt (&Guard)) {
    return FALSE;
  }

  Ok = AsmSafeReadMsr64 (Msr, OutVal);
  EndSafeIdt (&Guard, Ok, OutFaultVec, OutErrCode);
  return Ok;
}

BOOLEAN
AgentSafeWriteMsr64 (
  IN  UINT32  Msr,
  IN  UINT64  Val,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  )
{
  SAFE_IDT_GUARD  Guard;
  BOOLEAN         Ok;

  if (!BeginSafeIdt (&Guard)) {
    return FALSE;
  }

  Ok = AsmSafeWriteMsr64 (Msr, Val);
  EndSafeIdt (&Guard, Ok, OutFaultVec, OutErrCode);
  return Ok;
}

BOOLEAN
AgentSafeMemRead (
  IN  UINTN   Addr,
  IN  UINT32  WidthBits,
  OUT UINT64  *OutVal,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  )
{
  SAFE_IDT_GUARD  Guard;
  BOOLEAN         Ok;

  if (OutVal == NULL) {
    return FALSE;
  }

  *OutVal = 0;
  if (!BeginSafeIdt (&Guard)) {
    return FALSE;
  }

  Ok = AsmSafeMemRead (Addr, WidthBits, OutVal);
  EndSafeIdt (&Guard, Ok, OutFaultVec, OutErrCode);
  return Ok;
}

BOOLEAN
AgentSafeMemWrite (
  IN  UINTN   Addr,
  IN  UINT32  WidthBits,
  IN  UINT64  Val,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  )
{
  SAFE_IDT_GUARD  Guard;
  BOOLEAN         Ok;

  if (!BeginSafeIdt (&Guard)) {
    return FALSE;
  }

  Ok = AsmSafeMemWrite (Addr, WidthBits, Val);
  EndSafeIdt (&Guard, Ok, OutFaultVec, OutErrCode);
  return Ok;
}

CONST CHAR8 *
AgentSafeFaultName (
  IN UINT32  FaultVec
  )
{
  if (FaultVec == 13U) {
    return "GP";
  }

  if (FaultVec == 14U) {
    return "PF";
  }

  return "EXC";
}
