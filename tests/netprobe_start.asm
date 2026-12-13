BITS 64
SECTION .text
GLOBAL _start
EXTERN main
_start:
    xor ebp, ebp
    and rsp, -16
    call main
    mov edi, eax
    mov eax, 60
    syscall
.hang:
    hlt
    jmp .hang
