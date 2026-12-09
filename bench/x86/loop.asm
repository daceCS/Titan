; target: x86
.text
main:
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
    mov eax, 1
    int 0x80
    mov eax, 10
    int 0x80
