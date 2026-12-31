;------------------------------------------------------------------------------
; @file
; X64 NASM #GP / #PF recovery stubs and exception-safe MSR / MMIO instructions.
;
; SPDX-License-Identifier: BSD-2-Clause-Patent
;------------------------------------------------------------------------------

%include "Nasm.inc"

    DEFAULT REL

extern ASM_PFX(AgentSafeRunRecoverC)
extern ASM_PFX(AgentSafeRunPreemptC)

    SECTION .data
mSafeRecoveryRip:   dq 0
mSafeFaultErrCode:  dq 0
mSafeFaultVector:   dd 0
                    dd 0
mRunGuardActive:    dq 0
mRunFaulted:        dq 0
mRunFaultVec:       dd 0
                    dd 0
mRunFaultErr:       dq 0
mRunFaultRip:       dq 0
mRunFaultCr2:       dq 0
mRunRecStackTop:    dq 0
mRunPreemptPending: dq 0
mRunImgBase:        dq 0
mRunImgEnd:         dq 0

global ASM_PFX(gAgentSafeOrigIrqHandlers)
ASM_PFX(gAgentSafeOrigIrqHandlers):
    times 224 dq 0

    SECTION .text

;------------------------------------------------------------------------------
; Interrupt frame with ErrorCode (CPL0, 64-bit) after `push rax`:
;   [rsp + 0x00] = saved RAX
;   [rsp + 0x08] = ErrorCode
;   [rsp + 0x10] = RIP
;   [rsp + 0x18] = CS
;   [rsp + 0x20] = RFLAGS
;------------------------------------------------------------------------------
global ASM_PFX(AgentSafeGpStub)
ASM_PFX(AgentSafeGpStub):
    mov     dword [mSafeFaultVector], 13
    jmp     AgentSafeFaultCommon

global ASM_PFX(AgentSafePfStub)
ASM_PFX(AgentSafePfStub):
    mov     dword [mSafeFaultVector], 14

AgentSafeFaultCommon:
    push    rax
    mov     rax, [rsp + 0x08]
    mov     [mSafeFaultErrCode], rax
    mov     rax, [mSafeRecoveryRip]
    test    rax, rax
    jz      .Unhooked
    mov     [rsp + 0x10], rax
    xor     eax, eax
    mov     [mSafeRecoveryRip], rax
    pop     rax
    add     rsp, 8
    iretq
.Unhooked:
    cli
    hlt
    jmp     .Unhooked

;------------------------------------------------------------------------------
; BOOLEAN EFIAPI AsmSafeReadMsr64 (UINT32 Msr, UINT64 *OutVal);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeReadMsr64)
ASM_PFX(AsmSafeReadMsr64):
    mov     r8, rdx
    xor     eax, eax
    mov     dword [mSafeFaultVector], eax
    mov     [mSafeFaultErrCode], rax
    lea     rax, [rel .Fault]
    mov     [mSafeRecoveryRip], rax
    rdmsr
    xor     r9d, r9d
    mov     [mSafeRecoveryRip], r9
    shl     rdx, 32
    or      rax, rdx
    mov     [r8], rax
    mov     eax, 1
    ret
.Fault:
    xor     eax, eax
    mov     [mSafeRecoveryRip], rax
    ret

;------------------------------------------------------------------------------
; BOOLEAN EFIAPI AsmSafeWriteMsr64 (UINT32 Msr, UINT64 Val);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeWriteMsr64)
ASM_PFX(AsmSafeWriteMsr64):
    xor     eax, eax
    mov     dword [mSafeFaultVector], eax
    mov     [mSafeFaultErrCode], rax
    mov     eax, edx
    shr     rdx, 32
    lea     r9, [rel .Fault]
    mov     [mSafeRecoveryRip], r9
    wrmsr
    xor     r9d, r9d
    mov     [mSafeRecoveryRip], r9
    mov     eax, 1
    ret
.Fault:
    xor     eax, eax
    mov     [mSafeRecoveryRip], rax
    ret

;------------------------------------------------------------------------------
; BOOLEAN EFIAPI AsmSafeMemRead (UINTN Addr, UINT32 WidthBits, UINT64 *OutVal);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeMemRead)
ASM_PFX(AsmSafeMemRead):
    xor     eax, eax
    mov     dword [mSafeFaultVector], eax
    mov     [mSafeFaultErrCode], rax
    lea     r9, [rel .Fault]
    mov     [mSafeRecoveryRip], r9
    cmp     edx, 8
    je      .Read8
    cmp     edx, 16
    je      .Read16
    cmp     edx, 32
    je      .Read32
    cmp     edx, 64
    je      .Read64
    xor     r9d, r9d
    mov     [mSafeRecoveryRip], r9
    ret
.Read8:
    movzx   eax, byte [rcx]
    jmp     .Ok
.Read16:
    movzx   eax, word [rcx]
    jmp     .Ok
.Read32:
    mov     eax, dword [rcx]
    jmp     .Ok
.Read64:
    mov     rax, qword [rcx]
.Ok:
    xor     r9d, r9d
    mov     [mSafeRecoveryRip], r9
    mov     [r8], rax
    mov     eax, 1
    ret
.Fault:
    xor     eax, eax
    mov     [mSafeRecoveryRip], rax
    ret

;------------------------------------------------------------------------------
; BOOLEAN EFIAPI AsmSafeMemWrite (UINTN Addr, UINT32 WidthBits, UINT64 Val);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeMemWrite)
ASM_PFX(AsmSafeMemWrite):
    xor     eax, eax
    mov     dword [mSafeFaultVector], eax
    mov     [mSafeFaultErrCode], rax
    mov     rax, r8
    lea     r9, [rel .Fault]
    mov     [mSafeRecoveryRip], r9
    cmp     edx, 8
    je      .Write8
    cmp     edx, 16
    je      .Write16
    cmp     edx, 32
    je      .Write32
    cmp     edx, 64
    je      .Write64
    xor     r9d, r9d
    mov     [mSafeRecoveryRip], r9
    xor     eax, eax
    ret
.Write8:
    mov     byte [rcx], al
    jmp     .Ok
.Write16:
    mov     word [rcx], ax
    jmp     .Ok
.Write32:
    mov     dword [rcx], eax
    jmp     .Ok
.Write64:
    mov     qword [rcx], rax
.Ok:
    xor     r9d, r9d
    mov     [mSafeRecoveryRip], r9
    mov     eax, 1
    ret
.Fault:
    xor     eax, eax
    mov     [mSafeRecoveryRip], rax
    ret

;------------------------------------------------------------------------------
; UINT32 EFIAPI AsmSafeGetFaultVector (VOID);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeGetFaultVector)
ASM_PFX(AsmSafeGetFaultVector):
    mov     eax, dword [mSafeFaultVector]
    ret

;------------------------------------------------------------------------------
; UINT64 EFIAPI AsmSafeGetFaultErrCode (VOID);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeGetFaultErrCode)
ASM_PFX(AsmSafeGetFaultErrCode):
    mov     rax, [mSafeFaultErrCode]
    ret

;------------------------------------------------------------------------------
; StartImage() CPU exception sandbox stubs (vectors 0, 6, 12, 13, 14, 17).
;------------------------------------------------------------------------------
AgentSafeRunUnhooked:
    cli
    hlt
    jmp     AgentSafeRunUnhooked

global ASM_PFX(AgentSafeRunDeStub)
ASM_PFX(AgentSafeRunDeStub):
    cmp     qword [mRunGuardActive], 0
    je      AgentSafeRunUnhooked
    mov     dword [mRunFaultVec], 0
    jmp     AgentSafeRunNoErrCommon

global ASM_PFX(AgentSafeRunUdStub)
ASM_PFX(AgentSafeRunUdStub):
    cmp     qword [mRunGuardActive], 0
    je      AgentSafeRunUnhooked
    mov     dword [mRunFaultVec], 6
    jmp     AgentSafeRunNoErrCommon

; No-error-code frame after `push rax`:
;   [rsp + 0x00] = saved RAX
;   [rsp + 0x08] = RIP
;   [rsp + 0x10] = CS
;   [rsp + 0x18] = RFLAGS
AgentSafeRunNoErrCommon:
    push    rax
    xor     eax, eax
    mov     [mRunGuardActive], rax
    mov     qword [mRunFaulted], 1
    mov     [mRunFaultErr], rax
    mov     [mRunFaultCr2], rax
    mov     rax, [rsp + 0x08]
    mov     [mRunFaultRip], rax
    lea     rax, [rel AgentSafeRunRecoveryTrampoline]
    mov     [rsp + 0x08], rax
    and     qword [rsp + 0x18], ~0x200
    pop     rax
    iretq

global ASM_PFX(AgentSafeRunSsStub)
ASM_PFX(AgentSafeRunSsStub):
    cmp     qword [mRunGuardActive], 0
    je      AgentSafeRunUnhooked
    mov     dword [mRunFaultVec], 12
    jmp     AgentSafeRunErrCommon

global ASM_PFX(AgentSafeRunGpStub)
ASM_PFX(AgentSafeRunGpStub):
    cmp     qword [mRunGuardActive], 0
    je      AgentSafeRunUnhooked
    mov     dword [mRunFaultVec], 13
    jmp     AgentSafeRunErrCommon

global ASM_PFX(AgentSafeRunPfStub)
ASM_PFX(AgentSafeRunPfStub):
    cmp     qword [mRunGuardActive], 0
    je      AgentSafeRunUnhooked
    mov     dword [mRunFaultVec], 14
    jmp     AgentSafeRunErrCommon

global ASM_PFX(AgentSafeRunAcStub)
ASM_PFX(AgentSafeRunAcStub):
    cmp     qword [mRunGuardActive], 0
    je      AgentSafeRunUnhooked
    mov     dword [mRunFaultVec], 17

; Error-code frame after `push rax`:
;   [rsp + 0x00] = saved RAX
;   [rsp + 0x08] = ErrorCode
;   [rsp + 0x10] = RIP
;   [rsp + 0x18] = CS
;   [rsp + 0x20] = RFLAGS
AgentSafeRunErrCommon:
    push    rax
    xor     eax, eax
    mov     [mRunGuardActive], rax
    mov     qword [mRunFaulted], 1
    mov     rax, [rsp + 0x08]
    mov     [mRunFaultErr], rax
    mov     rax, [rsp + 0x10]
    mov     [mRunFaultRip], rax
    cmp     dword [mRunFaultVec], 14
    jne     .NotPf
    mov     rax, cr2
    mov     [mRunFaultCr2], rax
    jmp     .SetRet
.NotPf:
    xor     eax, eax
    mov     [mRunFaultCr2], rax
.SetRet:
    lea     rax, [rel AgentSafeRunRecoveryTrampoline]
    mov     [rsp + 0x10], rax
    and     qword [rsp + 0x20], ~0x200
    pop     rax
    add     rsp, 8
    iretq

AgentSafeRunRecoveryTrampoline:
    mov     rsp, [mRunRecStackTop]
    and     rsp, -16
    sub     rsp, 32
    call    ASM_PFX(AgentSafeRunRecoverC)
.Halt:
    cli
    hlt
    jmp     .Halt

;------------------------------------------------------------------------------
; VOID EFIAPI AsmSafeRunArm (UINTN RecStackTop);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeRunArm)
ASM_PFX(AsmSafeRunArm):
    xor     eax, eax
    mov     [mRunFaulted], rax
    mov     dword [mRunFaultVec], eax
    mov     [mRunFaultErr], rax
    mov     [mRunFaultRip], rax
    mov     [mRunFaultCr2], rax
    mov     [mRunPreemptPending], rax
    mov     [mRunRecStackTop], rcx
    mov     qword [mRunGuardActive], 1
    ret

;------------------------------------------------------------------------------
; VOID EFIAPI AsmSafeRunDisarm (VOID);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeRunDisarm)
ASM_PFX(AsmSafeRunDisarm):
    xor     eax, eax
    mov     [mRunGuardActive], rax
    mov     [mRunPreemptPending], rax
    ret

;------------------------------------------------------------------------------
; VOID EFIAPI AsmSafeRunSetImageRange (UINTN Base, UINTN End);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeRunSetImageRange)
ASM_PFX(AsmSafeRunSetImageRange):
    mov     [mRunImgBase], rcx
    mov     [mRunImgEnd], rdx
    xor     eax, eax
    mov     [mRunPreemptPending], rax
    ret

;------------------------------------------------------------------------------
; VOID EFIAPI AsmSafeRunRequestPreempt (VOID);
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeRunRequestPreempt)
ASM_PFX(AsmSafeRunRequestPreempt):
    mov     qword [mRunPreemptPending], 1
    ret

;------------------------------------------------------------------------------
; IRQ IRET-redirect trampoline (vectors 32..255).
; Firmware ISR + EOI + NestedInterruptRestoreTPL always run to completion;
; only the interrupted RIP inside [mRunImgBase, mRunImgEnd) is redirected.
;------------------------------------------------------------------------------
AgentSafeRunPreemptTrampoline:
    cli
    mov     rsp, [mRunRecStackTop]
    and     rsp, -16
    sub     rsp, 32
    call    ASM_PFX(AgentSafeRunPreemptC)
.Halt:
    cli
    hlt
    jmp     .Halt

AgentSafeIrqCommon:
    push    rax
    push    rcx
    cmp     qword [mRunPreemptPending], 0
    je      .ChainOrig
    mov     rax, [rsp + 0x18]
    cmp     rax, [mRunImgBase]
    jb      .ChainOrig
    cmp     rax, [mRunImgEnd]
    jae     .ChainOrig
    mov     qword [mRunPreemptPending], 0
    lea     rax, [rel AgentSafeRunPreemptTrampoline]
    mov     [rsp + 0x18], rax
.ChainOrig:
    mov     ecx, dword [rsp + 0x10]
    lea     rax, [rel ASM_PFX(gAgentSafeOrigIrqHandlers)]
    mov     rax, [rax + rcx*8]
    mov     [rsp + 0x10], rax
    pop     rcx
    pop     rax
    ret

%assign i 0
%rep 224
AgentSafeIrqStub_%+ i:
    push    qword i
    jmp     AgentSafeIrqCommon
%assign i i+1
%endrep

    SECTION .data
global ASM_PFX(gAgentSafeIrqStubs)
ASM_PFX(gAgentSafeIrqStubs):
%assign i 0
%rep 224
    dq AgentSafeIrqStub_%+ i
%assign i i+1
%endrep

    SECTION .text

;------------------------------------------------------------------------------
; BOOLEAN EFIAPI AsmSafeRunGetFault (
;   UINT32 *OutVec, UINT64 *OutErr, UINT64 *OutRip, UINT64 *OutCr2
;   );
;------------------------------------------------------------------------------
global ASM_PFX(AsmSafeRunGetFault)
ASM_PFX(AsmSafeRunGetFault):
    cmp     qword [mRunFaulted], 0
    je      .NoFault
    test    rcx, rcx
    jz      .SkipVec
    mov     eax, dword [mRunFaultVec]
    mov     [rcx], eax
.SkipVec:
    test    rdx, rdx
    jz      .SkipErr
    mov     rax, [mRunFaultErr]
    mov     [rdx], rax
.SkipErr:
    test    r8, r8
    jz      .SkipRip
    mov     rax, [mRunFaultRip]
    mov     [r8], rax
.SkipRip:
    test    r9, r9
    jz      .SkipCr2
    mov     rax, [mRunFaultCr2]
    mov     [r9], rax
.SkipCr2:
    mov     eax, 1
    ret
.NoFault:
    xor     eax, eax
    ret
