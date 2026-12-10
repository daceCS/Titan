# cache.asm: sums a 16 x 16 matrix of words twice, row by row and then column
# by column. Open Tools > Data Cache Simulator (or Memory Reference
# Visualization) and run it: row order reuses each cache block, column order
# keeps missing. Try a bigger cache or other block sizes.
        .data
matrix: .word 0:256
        .text
main:   la   $s0, matrix
        li   $t0, 0             # fill matrix[i] = i
fill:   sll  $t1, $t0, 2
        addu $t1, $t1, $s0
        sw   $t0, 0($t1)
        addiu $t0, $t0, 1
        blt  $t0, 256, fill

        li   $s1, 0             # sum by rows
        li   $t0, 0             # row
rrow:   li   $t1, 0             # column
rcol:   sll  $t2, $t0, 4
        addu $t2, $t2, $t1
        sll  $t2, $t2, 2
        addu $t2, $t2, $s0
        lw   $t3, 0($t2)
        addu $s1, $s1, $t3
        addiu $t1, $t1, 1
        blt  $t1, 16, rcol
        addiu $t0, $t0, 1
        blt  $t0, 16, rrow

        li   $s2, 0             # sum by columns
        li   $t1, 0             # column
ccol:   li   $t0, 0             # row
crow:   sll  $t2, $t0, 4
        addu $t2, $t2, $t1
        sll  $t2, $t2, 2
        addu $t2, $t2, $s0
        lw   $t3, 0($t2)
        addu $s2, $s2, $t3
        addiu $t0, $t0, 1
        blt  $t0, 16, crow
        addiu $t1, $t1, 1
        blt  $t1, 16, ccol

        li   $v0, 1             # both sums are 32640
        move $a0, $s1
        syscall
        li   $v0, 11
        li   $a0, ' '
        syscall
        li   $v0, 1
        move $a0, $s2
        syscall
        li   $v0, 10
        syscall
