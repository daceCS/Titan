; target: x86
.text
main:
    mov eax, 30
    call fib
    mov ebx, eax
    jmp done
fib:
    cmp eax, 2
    jl fib_ret
    push eax
    dec eax
    call fib
    pop edx
    push eax
    lea eax, [edx-2]
    call fib
    pop edx
    add eax, edx
fib_ret:
    ret
done:
    mov eax, 1
    int 0x80
    mov eax, 10
    int 0x80
