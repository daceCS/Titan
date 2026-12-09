@ ARM Thumb, no hardware limits: sum 1..10 and print it.   target: thumb
@ For a board, use   target: stm32f1   (Cortex-M3)   or   target: rp2040   (Raspberry Pi Pico)
@ Services (svc #0): number in r7, argument in r0:
@   1 print int, 4 print string, 5 read int, 10 exit, 11 print char, 17 exit(code)
.text
main:
    movs r4, #0          @ sum
    movs r5, #1          @ i
loop:
    adds r4, r4, r5
    adds r5, r5, #1
    cmp  r5, #10
    ble  loop
    adr  r0, msg
    movs r7, #4
    svc  #0              @ print string
    movs r0, r4
    movs r7, #1
    svc  #0              @ print int
    movs r0, #10
    movs r7, #11
    svc  #0              @ print '\n'
    movs r7, #10
    svc  #0              @ exit
.align 2
msg: .asciz "Sum 1..10 = "
