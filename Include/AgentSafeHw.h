/** @file
  Hardware exception-safe x86 MSR and physical/MMIO memory access helpers.
  Uses a temporary RW IDT copy to trap #GP (vec 13) and #PF (vec 14) safely.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include <Uefi.h>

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

CONST CHAR8 *
AgentSafeFaultName (
  IN UINT32  FaultVec
  );
