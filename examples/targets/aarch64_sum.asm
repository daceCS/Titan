// AArch64, no hardware limits: sum 1..10 and print it.   target: aarch64
// For the Raspberry Pi 4 (Cortex-A72, 64 MB), use   target: pi4
// Services (svc #0): number in x8, argument in x0:
//   1 print int, 4 print string, 5 read int, 10 exit, 11 print char, 17 exit(code)
.text
main:
    mov  x4, #0
    mov  x5, #1
loop:
    add  x4, x4, x5
    add  x5, x5, #1
    cmp  x5, #10
    b.le loop
    adr  x0, msg
    mov  x8, #4
    svc  #0
    mov  x0, x4
    mov  x8, #1
    svc  #0
    mov  x0, #10
    mov  x8, #11
    svc  #0
    mov  x8, #10
    svc  #0
.align 2
msg: .asciz "Sum 1..10 = "
