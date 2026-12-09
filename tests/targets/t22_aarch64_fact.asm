// target: aarch64
// 10! with a call, a multiply loop and ret.
main:
    mov  x0, #10
    bl   fact
    mov  x8, #1
    svc  #0
    mov  x0, #10
    mov  x8, #11
    svc  #0
    mov  x8, #10
    svc  #0
fact:
    mov  x1, #1
again: mul x1, x1, x0
    subs x0, x0, #1
    b.ne again
    mov  x0, x1
    ret
