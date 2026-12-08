# Edge cases for the fused lw/lb/madd steps (see CPU::decode). tests/fuse/check.sh runs
# this with and without fusion, stopping after every possible instruction count, and
# requires identical registers, HI/LO, pc and output.
        .data
        .align 2
words:  .word 0x01000003, -5, 0x7fffffff, 0x80000000, 123456, -1, 77, 0x00ff00ff
bytes:  .byte 1, -2, 127, -128, 5, -1, 9, 100
        .align 2
ptrs:   .word bytes
        .text
main:
        la    $a1, words
        la    $a2, bytes
        # a chain of four steps starting with mult, then madd with swapped operands
        lw    $t0, 0($a1)
        lb    $t1, 0($a2)
        mult  $t0, $t1
        lw    $t0, 4($a1)
        lb    $t1, 1($a2)
        madd  $t1, $t0
        lw    $t0, 8($a1)
        lb    $t1, 2($a2)
        madd  $t0, $t1
        lw    $t0, 12($a1)
        lb    $t1, 3($a2)
        madd  $t0, $t1
        mfhi  $s0
        mflo  $s1
        # the lb's base register is the lw's destination
        la    $a3, ptrs
        lw    $t2, 0($a3)
        lb    $t3, 4($t2)
        madd  $t2, $t3
        # not fusible: madd uses another register, and lw/lb into the same register
        lw    $t4, 16($a1)
        lb    $t5, 5($a2)
        madd  $t4, $t4
        lw    $t6, 20($a1)
        lb    $t6, 6($a2)
        madd  $t6, $t6
        # pattern split across a jump target: entering at the lb
        j     mid
        lw    $t7, 24($a1)
mid:    lb    $t8, 7($a2)
        madd  $t7, $t8
        # a long chain like a long unrolled dot-product kernel (also crosses into the next page if long enough)
        li    $s2, 40
loop:   lw    $t0, 0($a1)
        lb    $t1, 0($a2)
        madd  $t0, $t1
        lw    $t0, 4($a1)
        lb    $t1, 1($a2)
        madd  $t0, $t1
        lw    $t0, 28($a1)
        lb    $t1, 7($a2)
        madd  $t0, $t1
        addiu $s2, $s2, -1
        bnez  $s2, loop
        mfhi  $s3
        mflo  $s4
        li    $v0, 1
        move  $a0, $s0
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $s1
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $s3
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $s4
        syscall
        li    $v0, 11
        li    $a0, '\n'
        syscall
        # finally a fused lw whose lb faults (address out of range): an error at the lb
        lw    $t0, 0($a1)
        lb    $t1, 0($zero)
        madd  $t0, $t1
        li    $v0, 10
        syscall
