; SPDX-License-Identifier: GPL-3.0-or-later
; WinXNU JIT runtime entry/exit/helper trampoline (MASM x64, Windows x64 ABI)

.code

; Arm64CpuState field offsets (must match src/jit/cpu_state.h)
STATE_EXIT_REASON EQU 118h

; Saved frame layout inside winxnu_jit_enter:
;   At entry: rsp % 16 == 8 (return address pushed by caller)
;   8 GPR pushes (64 bytes): rsp % 16 == 8
;   sub rsp, 0C8h (200 bytes = 12*16 + 8): rsp % 16 == 0
;   [rsp + 00h .. 1Fh] : 32-byte Win64 shadow space
;   [rsp + 20h .. BFh] : saved xmm6..xmm15 (10 * 16 = 160 bytes, 16-byte aligned)
FRAME_SIZE EQU 0C8h

; uint32_t winxnu_jit_enter(Arm64CpuState* state, void* host_entry)
;   rcx = state
;   rdx = host_entry
PUBLIC winxnu_jit_enter
winxnu_jit_enter PROC FRAME
    push rbx
    .pushreg rbx
    push rbp
    .pushreg rbp
    push rdi
    .pushreg rdi
    push rsi
    .pushreg rsi
    push r12
    .pushreg r12
    push r13
    .pushreg r13
    push r14
    .pushreg r14
    push r15
    .pushreg r15
    sub rsp, FRAME_SIZE
    .allocstack FRAME_SIZE
    movdqa XMMWORD PTR [rsp + 020h], xmm6
    .savexmm128 xmm6, 020h
    movdqa XMMWORD PTR [rsp + 030h], xmm7
    .savexmm128 xmm7, 030h
    movdqa XMMWORD PTR [rsp + 040h], xmm8
    .savexmm128 xmm8, 040h
    movdqa XMMWORD PTR [rsp + 050h], xmm9
    .savexmm128 xmm9, 050h
    movdqa XMMWORD PTR [rsp + 060h], xmm10
    .savexmm128 xmm10, 060h
    movdqa XMMWORD PTR [rsp + 070h], xmm11
    .savexmm128 xmm11, 070h
    movdqa XMMWORD PTR [rsp + 080h], xmm12
    .savexmm128 xmm12, 080h
    movdqa XMMWORD PTR [rsp + 090h], xmm13
    .savexmm128 xmm13, 090h
    movdqa XMMWORD PTR [rsp + 0A0h], xmm14
    .savexmm128 xmm14, 0A0h
    movdqa XMMWORD PTR [rsp + 0B0h], xmm15
    .savexmm128 xmm15, 0B0h
    .endprolog

    mov rbp, rcx
    jmp rdx
winxnu_jit_enter ENDP

; Jump target from translated guest code.
; Expects rbp = Arm64CpuState* and rsp matching winxnu_jit_enter's frame.
; Returns exit_reason in eax.
PUBLIC winxnu_jit_exit
winxnu_jit_exit PROC
    mov eax, DWORD PTR [rbp + STATE_EXIT_REASON]

    movdqa xmm6,  XMMWORD PTR [rsp + 020h]
    movdqa xmm7,  XMMWORD PTR [rsp + 030h]
    movdqa xmm8,  XMMWORD PTR [rsp + 040h]
    movdqa xmm9,  XMMWORD PTR [rsp + 050h]
    movdqa xmm10, XMMWORD PTR [rsp + 060h]
    movdqa xmm11, XMMWORD PTR [rsp + 070h]
    movdqa xmm12, XMMWORD PTR [rsp + 080h]
    movdqa xmm13, XMMWORD PTR [rsp + 090h]
    movdqa xmm14, XMMWORD PTR [rsp + 0A0h]
    movdqa xmm15, XMMWORD PTR [rsp + 0B0h]

    add rsp, FRAME_SIZE
    pop r15
    pop r14
    pop r13
    pop r12
    pop rsi
    pop rdi
    pop rbp
    pop rbx
    ret
winxnu_jit_exit ENDP

; Trampoline for calling a Win64 C helper from translated guest code.
;   rax = target C function pointer
;   rcx, rdx, r8, r9 = Win64 ABI arguments
; Preserves rbp and all non-volatile registers, aligns rsp to 16 bytes,
; and provides the required 32-byte Win64 shadow space.
PUBLIC winxnu_jit_call_c_helper
winxnu_jit_call_c_helper PROC
    push rbp
    mov rbp, rsp
    and rsp, -16
    sub rsp, 20h
    call rax
    mov rsp, rbp
    pop rbp
    ret
winxnu_jit_call_c_helper ENDP

END
