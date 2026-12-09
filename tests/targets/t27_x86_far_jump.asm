; target: x86
; A forward jump over 300 bytes needs the long encoding, which changes every later address.
main:
    mov  ecx, 0
    jmp  far_label
    .space 300
far_label:
    inc  ecx
    cmp  ecx, 3
    jl   far_label
    mov  ebx, ecx
    mov  eax, 1
    int  0x80
    mov  eax, 10
    int  0x80
