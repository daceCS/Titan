@ target: rp2040
@ Flash is read-only on the Pico: this store must stop the program with an error.
main:
    ldr  r0, =0x10000000
    movs r1, #1
    str  r1, [r0]
    movs r7, #10
    svc  #0
