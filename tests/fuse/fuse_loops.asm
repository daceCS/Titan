# Loop kernels (CPU::matchLoop / execLoop): the int8 matrix-multiply group loop
# shapes, with varied register assignments.
#   loop 1: two rows per word (pair shape), run of 8 steps, 3 groups, inside an
#           outer loop that runs it twice (so the second time is a cached match)
#   loop 2: three rows per word (triple shape), 3 groups
#   loop 3: like loop 1 but with the second product written into the register of
#           the second converted sum, so it must not match (runs instruction by
#           instruction and must still give the same results)
# tests/fuse/check.sh runs this with and without fusion, stopped after every
# instruction count, and compares registers (FP included), output and errors.
        .data
        .align 2
wpair:
        .word 1577058292, 1543503888, 1207959661, -201326600, 1526726659, -1325400041, 1308622768, -100663292
        .float 0.03186425, 0.03985587
        .word -218103911, -1526726706, 167772056, 1677721680, 587202610, 419430283, -436207492, -201326473
        .float 0.0330422, 0.03116257
        .word 536870825, 1426063236, -1862270968, -1979711600, 1644167089, 436207550, 1207959432, -738197513
        .float 0.02258602, 0.04227893
wtrip:
        .word 201293825, -469762051, -49149, -67133437, 402710529, -201293830, -268394498, -469786623
        .float 0.004440951, 0.03854811, 0.02061959
        .word -67133434, 402595834, -268492797, 469819388, -67108871, -67117052, 201342970, 201367548
        .float 0.014219, 0.005270066, 0.0172967
        .word 469803007, -268476422, -469811196, 335544313, 201285632, -32767, 268402689, -67149819
        .float 0.03254204, 0.006708891, 0.02161703
acts:   .byte -73, -127, -58, 94, 121, 122, 78, 24, -50, 99, -122, -74, -80, -27, 127, 91, 27, 37, 20, -102, -117, 126, -90, -73
        .align 2
ascale: .float 0.09389292, 0.0118193, 0.1259633
        .text
main:
        li    $s7, 2
outer:
        la    $s0, wpair
        la    $s1, acts
        la    $s2, ascale
        li    $s3, 3
        mtc1  $zero, $f13
        mtc1  $zero, $f14
loop1:
        lw    $t6, 0($s0)
        lb    $t7, 0($s1)
        mult  $t6, $t7
        lw    $t6, 4($s0)
        lb    $t7, 1($s1)
        madd  $t6, $t7
        lw    $t6, 8($s0)
        lb    $t7, 2($s1)
        madd  $t6, $t7
        lw    $t6, 12($s0)
        lb    $t7, 3($s1)
        madd  $t6, $t7
        lw    $t6, 16($s0)
        lb    $t7, 4($s1)
        madd  $t6, $t7
        lw    $t6, 20($s0)
        lb    $t7, 5($s1)
        madd  $t6, $t7
        lw    $t6, 24($s0)
        lb    $t7, 6($s1)
        madd  $t6, $t7
        lw    $t6, 28($s0)
        lb    $t7, 7($s1)
        madd  $t6, $t7
        mflo  $t0
        mfhi  $t1
        sll   $t2, $t0, 8
        sra   $t2, $t2, 8
        sll   $t1, $t1, 8
        srl   $t3, $t0, 24
        or    $t1, $t1, $t3
        srl   $t3, $t2, 31
        addu  $t1, $t1, $t3
        mtc1  $t2, $f8
        cvt.s.w $f8, $f8
        mtc1  $t1, $f9
        cvt.s.w $f9, $f9
        lwc1  $f10, 0($s2)
        lwc1  $f11, 32($s0)
        mul.s $f11, $f11, $f10
        mul.s $f11, $f11, $f8
        add.s $f13, $f13, $f11
        lwc1  $f12, 36($s0)
        mul.s $f12, $f12, $f10
        mul.s $f12, $f12, $f9
        add.s $f14, $f14, $f12
        addiu $s0, $s0, 40
        addiu $s1, $s1, 8
        addiu $s2, $s2, 4
        addiu $s3, $s3, -1
        bnez  $s3, loop1
        addiu $s7, $s7, -1
        bnez  $s7, outer
        mov.s $f20, $f13
        mov.s $f21, $f14
        la    $s0, wtrip
        la    $s1, acts
        la    $s2, ascale
        li    $s3, 3
        mtc1  $zero, $f13
        mtc1  $zero, $f14
        mtc1  $zero, $f15
loop2:
        lw    $t6, 0($s0)
        lb    $t7, 0($s1)
        mult  $t6, $t7
        lw    $t6, 4($s0)
        lb    $t7, 1($s1)
        madd  $t6, $t7
        lw    $t6, 8($s0)
        lb    $t7, 2($s1)
        madd  $t6, $t7
        lw    $t6, 12($s0)
        lb    $t7, 3($s1)
        madd  $t6, $t7
        lw    $t6, 16($s0)
        lb    $t7, 4($s1)
        madd  $t6, $t7
        lw    $t6, 20($s0)
        lb    $t7, 5($s1)
        madd  $t6, $t7
        lw    $t6, 24($s0)
        lb    $t7, 6($s1)
        madd  $t6, $t7
        lw    $t6, 28($s0)
        lb    $t7, 7($s1)
        madd  $t6, $t7
        mflo  $t0
        mfhi  $t1
        sll   $t2, $t0, 19
        sra   $t2, $t2, 19
        srl   $t3, $t0, 13
        sll   $t1, $t1, 19
        or    $t1, $t1, $t3
        srl   $t3, $t2, 31
        addu  $t1, $t1, $t3
        sll   $t3, $t1, 19
        sra   $t3, $t3, 19
        subu  $t1, $t1, $t3
        sra   $t1, $t1, 13
        mtc1  $t2, $f4
        cvt.s.w $f4, $f4
        mtc1  $t3, $f5
        cvt.s.w $f5, $f5
        mtc1  $t1, $f6
        cvt.s.w $f6, $f6
        lwc1  $f10, 0($s2)
        lwc1  $f11, 32($s0)
        mul.s $f11, $f11, $f10
        mul.s $f11, $f11, $f4
        add.s $f13, $f13, $f11
        lwc1  $f11, 36($s0)
        mul.s $f11, $f11, $f10
        mul.s $f11, $f11, $f5
        add.s $f14, $f14, $f11
        lwc1  $f11, 40($s0)
        mul.s $f11, $f11, $f10
        mul.s $f11, $f11, $f6
        add.s $f15, $f15, $f11
        addiu $s0, $s0, 44
        addiu $s1, $s1, 8
        addiu $s2, $s2, 4
        addiu $s3, $s3, -1
        bnez  $s3, loop2
        mov.s $f22, $f13
        mov.s $f23, $f14
        mov.s $f24, $f15
        la    $s0, wpair
        la    $s1, acts
        la    $s2, ascale
        li    $s3, 3
        mtc1  $zero, $f13
        mtc1  $zero, $f14
loop3:
        lw    $t6, 0($s0)
        lb    $t7, 0($s1)
        mult  $t6, $t7
        lw    $t6, 4($s0)
        lb    $t7, 1($s1)
        madd  $t6, $t7
        lw    $t6, 8($s0)
        lb    $t7, 2($s1)
        madd  $t6, $t7
        lw    $t6, 12($s0)
        lb    $t7, 3($s1)
        madd  $t6, $t7
        lw    $t6, 16($s0)
        lb    $t7, 4($s1)
        madd  $t6, $t7
        lw    $t6, 20($s0)
        lb    $t7, 5($s1)
        madd  $t6, $t7
        lw    $t6, 24($s0)
        lb    $t7, 6($s1)
        madd  $t6, $t7
        lw    $t6, 28($s0)
        lb    $t7, 7($s1)
        madd  $t6, $t7
        mflo  $t0
        mfhi  $t1
        sll   $t2, $t0, 8
        sra   $t2, $t2, 8
        sll   $t1, $t1, 8
        srl   $t3, $t0, 24
        or    $t1, $t1, $t3
        srl   $t3, $t2, 31
        addu  $t1, $t1, $t3
        mtc1  $t2, $f8
        cvt.s.w $f8, $f8
        mtc1  $t1, $f9
        cvt.s.w $f9, $f9
        lwc1  $f10, 0($s2)
        lwc1  $f11, 32($s0)
        mul.s $f11, $f11, $f10
        mul.s $f11, $f11, $f8
        add.s $f13, $f13, $f11
        lwc1  $f9, 36($s0)
        mul.s $f9, $f9, $f10
        mul.s $f9, $f9, $f9
        add.s $f14, $f14, $f9
        addiu $s0, $s0, 40
        addiu $s1, $s1, 8
        addiu $s2, $s2, 4
        addiu $s3, $s3, -1
        bnez  $s3, loop3
        mov.s $f25, $f13
        mov.s $f26, $f14
        li    $v0, 2
        mov.s $f12, $f20
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 2
        mov.s $f12, $f21
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 2
        mov.s $f12, $f22
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 2
        mov.s $f12, $f23
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 2
        mov.s $f12, $f24
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 2
        mov.s $f12, $f25
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 2
        mov.s $f12, $f26
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 11
        li    $a0, '\n'
        syscall
        li    $v0, 10
        syscall
