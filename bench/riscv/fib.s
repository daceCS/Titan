# target: rv32
.text
main:
    li a0, 30
    jal ra, fib
    li a7, 1
    ecall
    li a7, 10
    ecall
fib:
    slti t0, a0, 2
    beqz t0, rec
    ret
rec:
    addi sp, sp, -12
    sw ra, 8(sp)
    sw a0, 4(sp)
    addi a0, a0, -1
    jal ra, fib
    sw a0, 0(sp)
    lw a0, 4(sp)
    addi a0, a0, -2
    jal ra, fib
    lw t0, 0(sp)
    add a0, a0, t0
    lw ra, 8(sp)
    addi sp, sp, 12
    ret
