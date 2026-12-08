# Recursive functions using the stack.
        .text
main:   li   $a0, 15
        jal  fib
        move $a0, $v0
        li   $v0, 1
        syscall                  # 610
        li   $v0, 11
        li   $a0, 10
        syscall
        li   $a0, 10
        jal  fact
        move $a0, $v0
        li   $v0, 1
        syscall                  # 3628800
        li   $v0, 10
        syscall

fib:    blt  $a0, 2, fibbase
        addi $sp, $sp, -12
        sw   $ra, 8($sp)
        sw   $s0, 4($sp)
        sw   $a0, 0($sp)
        addi $a0, $a0, -1
        jal  fib
        move $s0, $v0
        lw   $a0, 0($sp)
        addi $a0, $a0, -2
        jal  fib
        add  $v0, $v0, $s0
        lw   $s0, 4($sp)
        lw   $ra, 8($sp)
        addi $sp, $sp, 12
        jr   $ra
fibbase: move $v0, $a0
        jr   $ra

fact:   bgtz $a0, factrec
        li   $v0, 1
        jr   $ra
factrec: addi $sp, $sp, -8
        sw   $ra, 4($sp)
        sw   $a0, 0($sp)
        addi $a0, $a0, -1
        jal  fact
        lw   $a0, 0($sp)
        mul  $v0, $v0, $a0
        lw   $ra, 4($sp)
        addi $sp, $sp, 8
        jr   $ra
