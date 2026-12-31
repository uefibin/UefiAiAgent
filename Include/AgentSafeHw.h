/** @file
  Hardware exception-safe x86 MSR and physical/MMIO memory access helpers.
  Uses a temporary RW IDT copy to trap #GP (vec 13) and #PF (vec 14) safely.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include <Uefi.h>
#include <Protocol/SimpleTextIn.h>

BOOLEAN
AgentSafeReadMsr64 (
  IN  UINT32  Msr,
  OUT UINT64  *OutVal,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  );

BOOLEAN
AgentSafeWriteMsr64 (
  IN  UINT32  Msr,
  IN  UINT64  Val,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  );

BOOLEAN
AgentSafeMemRead (
  IN  UINTN   Addr,
  IN  UINT32  WidthBits,
  OUT UINT64  *OutVal,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  );

BOOLEAN
AgentSafeMemWrite (
  IN  UINTN   Addr,
  IN  UINT32  WidthBits,
  IN  UINT64  Val,
  OUT UINT32  *OutFaultVec OPTIONAL,
  OUT UINT64  *OutErrCode  OPTIONAL
  );

typedef struct {
  BOOLEAN  Faulted;
  BOOLEAN  TimedOut;
  BOOLEAN  Cancelled;
  UINT32   ElapsedMs;
  UINT32   Vector;
  UINT64   ErrorCode;
  UINT64   Rip;
  UINT64   Cr2;
} AGENT_SAFE_FAULT_INFO;

EFI_STATUS
AgentSafeStartImage (
  IN  EFI_HANDLE                      ImageHandle,
  OUT UINTN                           *ExitDataSize OPTIONAL,
  OUT CHAR16                          **ExitData    OPTIONAL,
  IN  UINT32                          TimeoutSec,
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *EscConIn     OPTIONAL,
  OUT AGENT_SAFE_FAULT_INFO           *FaultInfo    OPTIONAL
  );

CONST CHAR8 *
AgentSafeFaultName (
  IN UINT32  FaultVec
  );
