; x86-64 NASM version for @specy/x86: same instructions as loop.asm; the result is left in ebx
global _start
section .text
_start:
    xor ecx, ecx
    xor ebx, ebx
loop1:
    add ebx, ecx
    mov edx, ebx
    xor edx, ecx
    shl edx, 1
    inc ecx
    cmp ecx, 20000000
    jne loop1
    mov rax, 60
    xor rdi, rdi
    syscall
