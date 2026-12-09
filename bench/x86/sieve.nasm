; x86-64 NASM version for @specy/x86: same instructions as sieve.asm; the result is left in ebx
global _start
section .bss
flags: resb 2000000
section .text
_start:
    mov edi, 5
rep1:
    mov esi, flags
    xor ecx, ecx
clr:
    mov byte [esi+ecx], 0
    inc ecx
    cmp ecx, 2000000
    jne clr
    mov ecx, 2
    xor ebx, ebx
outer:
    mov eax, ecx
    imul eax, ecx
    cmp eax, 2000000
    jge count
    cmp byte [esi+ecx], 0
    jne next
inner:
    mov byte [esi+eax], 1
    add eax, ecx
    cmp eax, 2000000
    jl inner
next:
    inc ecx
    jmp outer
count:
    mov ecx, 2
cnt:
    cmp byte [esi+ecx], 0
    jne skip
    inc ebx
skip:
    inc ecx
    cmp ecx, 2000000
    jne cnt
    dec edi
    jnz rep1
    mov rax, 60
    xor rdi, rdi
    syscall
