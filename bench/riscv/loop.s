# target: rv32
.text
main:
    li t0, 0
    li t1, 20000000
    li t2, 0
loop:
    add  t2, t2, t0
    xor  t3, t2, t0
    slli t3, t3, 1
    addi t0, t0, 1
    bne  t0, t1, loop
    mv a0, t2
    li a7, 1
    ecall
    li a7, 10
    ecall
