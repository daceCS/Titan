; x86-64 NASM version for @specy/x86: same instructions as fib.asm; the result is left in ebx
global _start
section .text
_start:
    mov eax, 30
    call fib
    mov ebx, eax
    jmp done
fib:
    cmp eax, 2
    jl fib_ret
    push rax
    dec eax
    call fib
    pop rdx
    push rax
    lea eax, [rdx-2]
    call fib
    pop rdx
    add eax, edx
fib_ret:
    ret
done:
    mov rax, 60
    xor rdi, rdi
    syscall
