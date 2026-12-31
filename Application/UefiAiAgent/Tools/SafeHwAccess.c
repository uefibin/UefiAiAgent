/** @file
  Temporary IDT copy guard for catching #GP (13) and #PF (14) during hardware
  MSR and physical/MMIO accesses so invalid addresses never freeze UEFI.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentSafeHw.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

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

VOID
EFIAPI
AgentSafeRunDeStub (
  VOID
  );

VOID
EFIAPI
AgentSafeRunUdStub (
  VOID
  );

VOID
EFIAPI
AgentSafeRunSsStub (
  VOID
  );

VOID
EFIAPI
AgentSafeRunGpStub (
  VOID
  );

VOID
EFIAPI
AgentSafeRunPfStub (
  VOID
  );

VOID
EFIAPI
AgentSafeRunAcStub (
  VOID
  );

VOID
EFIAPI
AsmSafeRunArm (
  IN UINTN  RecStackTop
  );

VOID
EFIAPI
AsmSafeRunDisarm (
  VOID
  );

VOID
EFIAPI
AsmSafeRunSetImageRange (
  IN UINTN  Base,
  IN UINTN  End
  );

VOID
EFIAPI
AsmSafeRunRequestPreempt (
  VOID
  );

extern UINT64  gAgentSafeOrigIrqHandlers[224];
extern UINT64  gAgentSafeIrqStubs[224];

BOOLEAN
EFIAPI
AsmSafeRunGetFault (
  OUT UINT32  *OutVec OPTIONAL,
  OUT UINT64  *OutErr OPTIONAL,
  OUT UINT64  *OutRip OPTIONAL,
  OUT UINT64  *OutCr2 OPTIONAL
  );

STATIC IA32_DESCRIPTOR                mRunOrigIdtr;
STATIC BOOLEAN                        mRunOrigIntState   = FALSE;
STATIC EFI_HANDLE                     mRunImgHandle      = NULL;
STATIC BASE_LIBRARY_JUMP_BUFFER       mRunFallbackJmp;
STATIC EFI_EVENT                      mWatchdogEvent     = NULL;
STATIC BOOLEAN                        mWatchdogArmed     = FALSE;
STATIC BOOLEAN                        mWatchdogTimedOut  = FALSE;
STATIC BOOLEAN                        mWatchdogCancelled = FALSE;
STATIC UINT32                         mWatchdogTicks     = 0;
STATIC UINT32                         mWatchdogTimeoutMs = 0;
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL *mWatchdogConIn    = NULL;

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

STATIC
UINT64
GetIdtGateHandler (
  IN CONST IA32_IDT_GATE_DESCRIPTOR  *Gate
  )
{
  if ((Gate == NULL) || (Gate->Bits.Selector == 0) || ((Gate->Bits.GateType & 0x80U) == 0)) {
    return 0;
  }

  return ((UINT64)Gate->Bits.OffsetLow) |
         ((UINT64)Gate->Bits.OffsetHigh << 16) |
         ((UINT64)Gate->Bits.OffsetUpper << 32);
}

STATIC
VOID
PatchIdtGateOffset (
  IN OUT IA32_IDT_GATE_DESCRIPTOR  *Gate,
  IN     UINTN                     HandlerAddr
  )
{
  Gate->Bits.OffsetLow   = (UINT32)(HandlerAddr & 0xFFFFU);
  Gate->Bits.OffsetHigh  = (UINT32)((HandlerAddr >> 16) & 0xFFFFU);
  Gate->Bits.OffsetUpper = (UINT32)((UINT64)HandlerAddr >> 32);
}

STATIC
VOID
EFIAPI
OnSafeStartWatchdog (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  BOOLEAN  TriggerCancel  = FALSE;
  BOOLEAN  TriggerTimeout = FALSE;
  UINT32   ElapsedMs;

  (VOID)Context;
  if (!mWatchdogArmed || (mRunImgHandle == NULL)) {
    return;
  }

  mWatchdogTicks++;
  ElapsedMs = mWatchdogTicks * 100U;

  if (mWatchdogConIn != NULL) {
    UINTN          I;
    EFI_INPUT_KEY  Key;
    for (I = 0; I < 4U; I++) {
      ZeroMem (&Key, sizeof (Key));
      if (EFI_ERROR (mWatchdogConIn->ReadKeyStroke (mWatchdogConIn, &Key))) {
        break;
      }

      if (Key.ScanCode == SCAN_ESC) {
        TriggerCancel = TRUE;
        break;
      }
    }
  }

  if (!TriggerCancel && (mWatchdogTimeoutMs > 0U) && (ElapsedMs >= mWatchdogTimeoutMs)) {
    TriggerTimeout = TRUE;
  }

  if (!TriggerCancel && !TriggerTimeout) {
    return;
  }

  mWatchdogArmed     = FALSE;
  mWatchdogCancelled = TriggerCancel;
  mWatchdogTimedOut  = (TriggerTimeout && !TriggerCancel);
  gBS->SetTimer (Event, TimerCancel, 0);
  AsmSafeRunRequestPreempt ();
}

VOID
EFIAPI
AgentSafeRunPreemptC (
  VOID
  )
{
  AsmSafeRunDisarm ();
  AsmWriteIdtr (&mRunOrigIdtr);
  SetInterruptState (mRunOrigIntState);
  if (mRunImgHandle != NULL) {
    gBS->Exit (mRunImgHandle, mWatchdogCancelled ? EFI_ABORTED : EFI_TIMEOUT, 0, NULL);
  }

  LongJump (&mRunFallbackJmp, 2);
}

VOID
EFIAPI
AgentSafeRunRecoverC (
  VOID
  )
{
  mWatchdogArmed = FALSE;
  if (mWatchdogEvent != NULL) {
    gBS->SetTimer (mWatchdogEvent, TimerCancel, 0);
  }

  AsmWriteIdtr (&mRunOrigIdtr);
  SetInterruptState (mRunOrigIntState);
  if (mRunImgHandle != NULL) {
    gBS->Exit (mRunImgHandle, EFI_ABORTED, 0, NULL);
  }

  LongJump (&mRunFallbackJmp, 1);
}

EFI_STATUS
AgentSafeStartImage (
  IN  EFI_HANDLE                      ImageHandle,
  OUT UINTN                           *ExitDataSize OPTIONAL,
  OUT CHAR16                          **ExitData    OPTIONAL,
  IN  UINT32                          TimeoutSec,
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *EscConIn     OPTIONAL,
  OUT AGENT_SAFE_FAULT_INFO           *FaultInfo    OPTIONAL
  )
{
  IA32_IDT_GATE_DESCRIPTOR  *TempIdt  = NULL;
  UINT8                     *RecStack = NULL;
  IA32_DESCRIPTOR           OrigIdtr;
  IA32_DESCRIPTOR           TempIdtr;
  BOOLEAN                   OrigIntState;
  UINTN                     CopyBytes;
  UINT16                    MinLimit;
  UINT16                    CsSel;
  UINTN                     JmpVal;
  EFI_STATUS                Status;

  if (FaultInfo != NULL) {
    ZeroMem (FaultInfo, sizeof (*FaultInfo));
  }

  TempIdt  = AllocateZeroPool (4096);
  RecStack = AllocateZeroPool (16384);
  if ((TempIdt == NULL) || (RecStack == NULL)) {
    if (TempIdt != NULL) {
      FreePool (TempIdt);
    }

    if (RecStack != NULL) {
      FreePool (RecStack);
    }

    return gBS->StartImage (ImageHandle, ExitDataSize, ExitData);
  }

  OrigIntState = SaveAndDisableInterrupts ();
  AsmReadIdtr (&OrigIdtr);

  CopyBytes = (UINTN)OrigIdtr.Limit + 1U;
  if (CopyBytes > 4096U) {
    CopyBytes = 4096U;
  }

  if ((OrigIdtr.Base != 0) && (CopyBytes > 0U)) {
    CopyMem (TempIdt, (CONST VOID *)(UINTN)OrigIdtr.Base, CopyBytes);
  }

  CsSel = (TempIdt[13].Bits.Selector != 0) ? (UINT16)TempIdt[13].Bits.Selector : AsmReadCs ();
  SetIdtGate (&TempIdt[0],  CsSel, (UINTN)AgentSafeRunDeStub);
  SetIdtGate (&TempIdt[6],  CsSel, (UINTN)AgentSafeRunUdStub);
  SetIdtGate (&TempIdt[12], CsSel, (UINTN)AgentSafeRunSsStub);
  SetIdtGate (&TempIdt[13], CsSel, (UINTN)AgentSafeRunGpStub);
  SetIdtGate (&TempIdt[14], CsSel, (UINTN)AgentSafeRunPfStub);
  SetIdtGate (&TempIdt[17], CsSel, (UINTN)AgentSafeRunAcStub);

  MinLimit       = (UINT16)(18U * sizeof (IA32_IDT_GATE_DESCRIPTOR) - 1U);
  TempIdtr.Base  = (UINTN)TempIdt;
  TempIdtr.Limit = (OrigIdtr.Limit > MinLimit) ? OrigIdtr.Limit : MinLimit;
  if (TempIdtr.Limit > 4095U) {
    TempIdtr.Limit = 4095U;
  }

  {
    EFI_LOADED_IMAGE_PROTOCOL  *Li     = NULL;
    UINTN                      ImgBase = 0;
    UINTN                      ImgEnd  = 0;

    if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Li)) &&
        (Li != NULL) && (Li->ImageBase != NULL) && (Li->ImageSize > 0))
    {
      ImgBase = (UINTN)Li->ImageBase;
      ImgEnd  = ImgBase + (UINTN)Li->ImageSize;
    }

    AsmSafeRunSetImageRange (ImgBase, ImgEnd);
    if ((ImgBase != 0) && (ImgEnd > ImgBase) && ((TimeoutSec > 0U) || (EscConIn != NULL))) {
      UINTN  Vec;
      for (Vec = 32U; Vec < 256U; Vec++) {
        UINT64  OrigH = 0;
        if (((Vec + 1U) * sizeof (IA32_IDT_GATE_DESCRIPTOR)) <= CopyBytes) {
          OrigH = GetIdtGateHandler (&TempIdt[Vec]);
        }

        gAgentSafeOrigIrqHandlers[Vec - 32U] = OrigH;
        if (OrigH != 0) {
          PatchIdtGateOffset (&TempIdt[Vec], (UINTN)gAgentSafeIrqStubs[Vec - 32U]);
        }
      }
    } else {
      ZeroMem (gAgentSafeOrigIrqHandlers, sizeof (gAgentSafeOrigIrqHandlers));
    }
  }

  mRunOrigIdtr       = OrigIdtr;
  mRunOrigIntState   = OrigIntState;
  mRunImgHandle      = ImageHandle;
  mWatchdogArmed     = FALSE;
  mWatchdogTimedOut  = FALSE;
  mWatchdogCancelled = FALSE;
  mWatchdogTicks     = 0;
  mWatchdogTimeoutMs = TimeoutSec * 1000U;
  mWatchdogConIn     = EscConIn;
  mWatchdogEvent     = NULL;

  if ((TimeoutSec > 0U) || (EscConIn != NULL)) {
    if (!EFI_ERROR (gBS->CreateEvent (
                           EVT_TIMER | EVT_NOTIFY_SIGNAL,
                           TPL_CALLBACK,
                           OnSafeStartWatchdog,
                           NULL,
                           &mWatchdogEvent
                           )) &&
        (mWatchdogEvent != NULL))
    {
      mWatchdogArmed = TRUE;
      if (EFI_ERROR (gBS->SetTimer (mWatchdogEvent, TimerPeriodic, 1000000ULL))) {
        mWatchdogArmed = FALSE;
        gBS->CloseEvent (mWatchdogEvent);
        mWatchdogEvent = NULL;
      }
    }
  }

  AsmSafeRunArm ((UINTN)RecStack + 16384U);

  JmpVal = SetJump (&mRunFallbackJmp);
  if (JmpVal == 0) {
    AsmWriteIdtr (&TempIdtr);
    SetInterruptState (OrigIntState);
    Status = gBS->StartImage (ImageHandle, ExitDataSize, ExitData);
    SaveAndDisableInterrupts ();
    mWatchdogArmed = FALSE;
    AsmSafeRunDisarm ();
    AsmWriteIdtr (&OrigIdtr);
    SetInterruptState (OrigIntState);
  } else {
    SaveAndDisableInterrupts ();
    mWatchdogArmed = FALSE;
    AsmSafeRunDisarm ();
    AsmWriteIdtr (&OrigIdtr);
    SetInterruptState (OrigIntState);
    if (JmpVal == 2) {
      Status = mWatchdogCancelled ? EFI_ABORTED : EFI_TIMEOUT;
    } else {
      Status = EFI_ABORTED;
    }
  }

  mWatchdogArmed = FALSE;
  if (mWatchdogEvent != NULL) {
    gBS->SetTimer (mWatchdogEvent, TimerCancel, 0);
    gBS->CloseEvent (mWatchdogEvent);
    mWatchdogEvent = NULL;
  }

  if (FaultInfo != NULL) {
    FaultInfo->Faulted = AsmSafeRunGetFault (
                           &FaultInfo->Vector,
                           &FaultInfo->ErrorCode,
                           &FaultInfo->Rip,
                           &FaultInfo->Cr2
                           );
    FaultInfo->TimedOut  = mWatchdogTimedOut;
    FaultInfo->Cancelled = mWatchdogCancelled;
    FaultInfo->ElapsedMs = mWatchdogTicks * 100U;
  }

  mWatchdogConIn = NULL;
  mRunImgHandle  = NULL;
  FreePool (RecStack);
  FreePool (TempIdt);
  return Status;
}

CONST CHAR8 *
AgentSafeFaultName (
  IN UINT32  FaultVec
  )
{
  switch (FaultVec) {
    case 0U:  return "DE";
    case 6U:  return "UD";
    case 12U: return "SS";
    case 13U: return "GP";
    case 14U: return "PF";
    case 17U: return "AC";
    default:  return "EXC";
  }
}
