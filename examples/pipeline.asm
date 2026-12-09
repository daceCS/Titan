# Sum an array: a load-use stall every iteration, and a taken branch.
        .data
arr:    .word 3, 1, 4, 1, 5, 9, 2, 6
        .text
main:   la   $s0, arr
        li   $t1, 8
        li   $t2, 0
loop:   lw   $t0, 0($s0)
        add  $t2, $t2, $t0
        addi $s0, $s0, 4
        addi $t1, $t1, -1
        bnez $t1, loop
        move $a0, $t2
        li   $v0, 1
        syscall
        li   $v0, 10
        syscall
