# target: rv32
.data
flags: .space 2000000
.text
main:
    li s7, 5
rep:
    la s0, flags
    li s1, 2000000
    li t0, 0
clr:
    add t1, s0, t0
    sb zero, 0(t1)
    addi t0, t0, 1
    bne t0, s1, clr
    li t0, 2
    li s2, 0
outer:
    mul t2, t0, t0
    bge t2, s1, count
    add t1, s0, t0
    lb t3, 0(t1)
    bnez t3, next
inner:
    add t1, s0, t2
    li t4, 1
    sb t4, 0(t1)
    add t2, t2, t0
    blt t2, s1, inner
next:
    addi t0, t0, 1
    j outer
count:
    li t0, 2
cnt:
    add t1, s0, t0
    lb t3, 0(t1)
    bnez t3, skip
    addi s2, s2, 1
skip:
    addi t0, t0, 1
    bne t0, s1, cnt
    addi s7, s7, -1
    bnez s7, rep
    mv a0, s2
    li a7, 1
    ecall
    li a7, 10
    ecall
