;------------------------------------------------------------------------------
; @file
; X64 NASM #GP / #PF recovery stubs and exception-safe MSR / MMIO instructions.
;
; SPDX-License-Identifier: BSD-2-Clause-Patent
;------------------------------------------------------------------------------

%include "Nasm.inc"

    DEFAULT REL

    SECTION .data
mSafeRecoveryRip:   dq 0
mSafeFaultErrCode:  dq 0
mSafeFaultVector:   dd 0
                    dd 0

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
