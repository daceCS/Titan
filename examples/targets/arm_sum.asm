@ ARM (A32), no hardware limits: sum 1..10 and print it.   target: arm
@ For the Raspberry Pi Zero (ARM1176, 16 MB), use   target: pi-zero
@ Services (svc #0): number in r7, argument in r0:
@   1 print int, 4 print string, 5 read int, 10 exit, 11 print char, 17 exit(code)
.text
main:
    mov  r4, #0
    mov  r5, #1
loop:
    add  r4, r4, r5
    add  r5, r5, #1
    cmp  r5, #10
    ble  loop
    adr  r0, msg
    mov  r7, #4
    svc  #0
    mov  r0, r4
    mov  r7, #1
    svc  #0
    mov  r0, #10
    mov  r7, #11
    svc  #0
    mov  r7, #10
    svc  #0
.align 2
msg: .asciz "Sum 1..10 = "
