; target: x86
; Reads an integer from stdin, squares it with a call, prints it; exits with code 7.
main:
    mov  eax, 5
    int  0x80
    call square
    mov  ebx, eax
    mov  eax, 1
    int  0x80
    mov  ebx, 10
    mov  eax, 11
    int  0x80
    mov  ebx, 7
    mov  eax, 17
    int  0x80
square:
    imul eax, eax
    ret
