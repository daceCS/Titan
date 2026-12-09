; x86 (32-bit, Intel syntax), no hardware limits: sum 1..10 and print it.   target: x86
; Services (int 0x80): number in eax, argument in ebx:
;   1 print int, 4 print string, 5 read int, 10 exit, 11 print char, 17 exit(code)
.text
main:
    mov esi, 0
    mov ecx, 1
loop:
    add esi, ecx
    inc ecx
    cmp ecx, 10
    jle loop
    mov ebx, msg
    mov eax, 4
    int 0x80
    mov ebx, esi
    mov eax, 1
    int 0x80
    mov ebx, 10
    mov eax, 11
    int 0x80
    mov eax, 10
    int 0x80
.data
msg: .asciz "Sum 1..10 = "
