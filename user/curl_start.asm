BITS 64
section .text
 global _start
 extern main
_start:
    xor rbp, rbp
    mov rdi, [rsp]
    lea rsi, [rsp + 8]
    lea rdx, [rsi + rdi*8 + 8]
    call main
    mov rdi, rax
    mov rax, 60
    syscall
.hang:
    hlt
    jmp .hang
