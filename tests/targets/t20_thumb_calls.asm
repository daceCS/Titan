@ target: thumb
@ Recursive factorial with bl and push/pop; exits with code 3.
main:
    movs r0, #6
    bl   fact
    bl   print_nl
    movs r0, #3
    movs r7, #17
    svc  #0
fact:                    @ r0 = n  ->  r0 = n!
    push {r4, lr}
    movs r4, r0
    cmp  r0, #1
    ble  base
    subs r0, r0, #1
    bl   fact
    muls r0, r4, r0
    pop  {r4, pc}
base:
    movs r0, #1
    pop  {r4, pc}
print_nl:
    push {lr}
    movs r7, #1
    svc  #0
    movs r0, #10
    movs r7, #11
    svc  #0
    pop  {pc}
