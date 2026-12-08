# Runs of fused lw/lb/madd steps (executed as one native dot product when possible):
# A starts with mult and uses extreme values, B is 64 steps like a long unrolled dot-product kernel,
# C crosses a page boundary, D's byte addresses wrap past 0xffffffff and fault at
# step 9 (the first 8 read MMIO, which also rules out the native path).
# tests/fuse/check.sh runs it with and without fusion, stopped after every
# instruction count, and requires identical state.
        .data
        .align 2
words:
        .word 2147483647, -2147483648, -1, 1, 16777219, -5, 123456789, -987654321
        .word -1499591369, 648258640, 154112043, 31936245, -1986441000, -284989606, -1847456881, -324187610
        .word 1922895273, -443753964, 2045500108, 1539610315, -903621226, -1371269749, 596628807, -548048381
        .word -1262897697, -798231825, -201071568, -859994195, 1264350247, -1099097093, 319647407, 108218145
        .word 1611203271, 985460000, 2062335288, -351659800, 1104411903, -47403134, 722481616, -799948340
        .word 838787215, 405315533, -188096662, 1460150526, 1909890774, 705028378, 865401654, 1382656421
        .word 724357918, -164517486, -1644561032, -1894276352, 1152051905, -1083986045, 1595245232, -1801389593
        .word -218238462, 212342801, 1646621017, 1371296473, 1650095621, 1965940573, -1499283267, -1390634256
        .word -1145312790, 382782559, -1018995515, -2129901735, 284933393, 1946040768, -1915585947, -462229085
bytes:
        .byte 127, -128, -1, 1, -128, 127, 0, 5
        .byte 76, 73, -75, 118, 77, -97, -31, -94
        .byte -22, 97, -45, -72, 46, -102, -76, -128
        .byte -51, -77, 58, -115, -92, -22, 64, -52
        .byte 1, 49, 58, 114, -66, -69, 121, 110
        .byte 117, 119, 31, -85, -55, -76, 47, 7
        .byte 117, -46, -117, -23, 57, -53, -115, 24
        .byte -82, 5, 59, -43, 54, -14, 40, -14
        .byte -29, -6, 77, -12, -26, 124, 54, -114
        .text
main:
        la    $a1, words
        la    $a2, bytes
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
        madd  $t1, $t0
        lw    $t0, 16($a1)
        lb    $t1, 4($a2)
        madd  $t0, $t1
        lw    $t0, 20($a1)
        lb    $t1, 5($a2)
        madd  $t1, $t0
        lw    $t0, 24($a1)
        lb    $t1, 6($a2)
        madd  $t0, $t1
        lw    $t0, 28($a1)
        lb    $t1, 7($a2)
        madd  $t1, $t0
        lw    $t0, 32($a1)
        lb    $t1, 8($a2)
        madd  $t0, $t1
        lw    $t0, 36($a1)
        lb    $t1, 9($a2)
        madd  $t1, $t0
        lw    $t0, 40($a1)
        lb    $t1, 10($a2)
        madd  $t0, $t1
        lw    $t0, 44($a1)
        lb    $t1, 11($a2)
        madd  $t1, $t0
        lw    $t0, 48($a1)
        lb    $t1, 12($a2)
        madd  $t0, $t1
        lw    $t0, 52($a1)
        lb    $t1, 13($a2)
        madd  $t1, $t0
        lw    $t0, 56($a1)
        lb    $t1, 14($a2)
        madd  $t0, $t1
        lw    $t0, 60($a1)
        lb    $t1, 15($a2)
        madd  $t1, $t0
        lw    $t0, 64($a1)
        lb    $t1, 16($a2)
        madd  $t0, $t1
        lw    $t0, 68($a1)
        lb    $t1, 17($a2)
        madd  $t1, $t0
        lw    $t0, 72($a1)
        lb    $t1, 18($a2)
        madd  $t0, $t1
        lw    $t0, 76($a1)
        lb    $t1, 19($a2)
        madd  $t1, $t0
        mfhi  $s0
        mflo  $s1
        lw    $t2, 0($a1)
        lb    $t3, 0($a2)
        madd  $t2, $t3
        lw    $t2, 4($a1)
        lb    $t3, 1($a2)
        madd  $t3, $t2
        lw    $t2, 8($a1)
        lb    $t3, 2($a2)
        madd  $t2, $t3
        lw    $t2, 12($a1)
        lb    $t3, 3($a2)
        madd  $t3, $t2
        lw    $t2, 16($a1)
        lb    $t3, 4($a2)
        madd  $t2, $t3
        lw    $t2, 20($a1)
        lb    $t3, 5($a2)
        madd  $t3, $t2
        lw    $t2, 24($a1)
        lb    $t3, 6($a2)
        madd  $t2, $t3
        lw    $t2, 28($a1)
        lb    $t3, 7($a2)
        madd  $t3, $t2
        lw    $t2, 32($a1)
        lb    $t3, 8($a2)
        madd  $t2, $t3
        lw    $t2, 36($a1)
        lb    $t3, 9($a2)
        madd  $t3, $t2
        lw    $t2, 40($a1)
        lb    $t3, 10($a2)
        madd  $t2, $t3
        lw    $t2, 44($a1)
        lb    $t3, 11($a2)
        madd  $t3, $t2
        lw    $t2, 48($a1)
        lb    $t3, 12($a2)
        madd  $t2, $t3
        lw    $t2, 52($a1)
        lb    $t3, 13($a2)
        madd  $t3, $t2
        lw    $t2, 56($a1)
        lb    $t3, 14($a2)
        madd  $t2, $t3
        lw    $t2, 60($a1)
        lb    $t3, 15($a2)
        madd  $t3, $t2
        lw    $t2, 64($a1)
        lb    $t3, 16($a2)
        madd  $t2, $t3
        lw    $t2, 68($a1)
        lb    $t3, 17($a2)
        madd  $t3, $t2
        lw    $t2, 72($a1)
        lb    $t3, 18($a2)
        madd  $t2, $t3
        lw    $t2, 76($a1)
        lb    $t3, 19($a2)
        madd  $t3, $t2
        lw    $t2, 80($a1)
        lb    $t3, 20($a2)
        madd  $t2, $t3
        lw    $t2, 84($a1)
        lb    $t3, 21($a2)
        madd  $t3, $t2
        lw    $t2, 88($a1)
        lb    $t3, 22($a2)
        madd  $t2, $t3
        lw    $t2, 92($a1)
        lb    $t3, 23($a2)
        madd  $t3, $t2
        lw    $t2, 96($a1)
        lb    $t3, 24($a2)
        madd  $t2, $t3
        lw    $t2, 100($a1)
        lb    $t3, 25($a2)
        madd  $t3, $t2
        lw    $t2, 104($a1)
        lb    $t3, 26($a2)
        madd  $t2, $t3
        lw    $t2, 108($a1)
        lb    $t3, 27($a2)
        madd  $t3, $t2
        lw    $t2, 112($a1)
        lb    $t3, 28($a2)
        madd  $t2, $t3
        lw    $t2, 116($a1)
        lb    $t3, 29($a2)
        madd  $t3, $t2
        lw    $t2, 120($a1)
        lb    $t3, 30($a2)
        madd  $t2, $t3
        lw    $t2, 124($a1)
        lb    $t3, 31($a2)
        madd  $t3, $t2
        lw    $t2, 128($a1)
        lb    $t3, 32($a2)
        madd  $t2, $t3
        lw    $t2, 132($a1)
        lb    $t3, 33($a2)
        madd  $t3, $t2
        lw    $t2, 136($a1)
        lb    $t3, 34($a2)
        madd  $t2, $t3
        lw    $t2, 140($a1)
        lb    $t3, 35($a2)
        madd  $t3, $t2
        lw    $t2, 144($a1)
        lb    $t3, 36($a2)
        madd  $t2, $t3
        lw    $t2, 148($a1)
        lb    $t3, 37($a2)
        madd  $t3, $t2
        lw    $t2, 152($a1)
        lb    $t3, 38($a2)
        madd  $t2, $t3
        lw    $t2, 156($a1)
        lb    $t3, 39($a2)
        madd  $t3, $t2
        lw    $t2, 160($a1)
        lb    $t3, 40($a2)
        madd  $t2, $t3
        lw    $t2, 164($a1)
        lb    $t3, 41($a2)
        madd  $t3, $t2
        lw    $t2, 168($a1)
        lb    $t3, 42($a2)
        madd  $t2, $t3
        lw    $t2, 172($a1)
        lb    $t3, 43($a2)
        madd  $t3, $t2
        lw    $t2, 176($a1)
        lb    $t3, 44($a2)
        madd  $t2, $t3
        lw    $t2, 180($a1)
        lb    $t3, 45($a2)
        madd  $t3, $t2
        lw    $t2, 184($a1)
        lb    $t3, 46($a2)
        madd  $t2, $t3
        lw    $t2, 188($a1)
        lb    $t3, 47($a2)
        madd  $t3, $t2
        lw    $t2, 192($a1)
        lb    $t3, 48($a2)
        madd  $t2, $t3
        lw    $t2, 196($a1)
        lb    $t3, 49($a2)
        madd  $t3, $t2
        lw    $t2, 200($a1)
        lb    $t3, 50($a2)
        madd  $t2, $t3
        lw    $t2, 204($a1)
        lb    $t3, 51($a2)
        madd  $t3, $t2
        lw    $t2, 208($a1)
        lb    $t3, 52($a2)
        madd  $t2, $t3
        lw    $t2, 212($a1)
        lb    $t3, 53($a2)
        madd  $t3, $t2
        lw    $t2, 216($a1)
        lb    $t3, 54($a2)
        madd  $t2, $t3
        lw    $t2, 220($a1)
        lb    $t3, 55($a2)
        madd  $t3, $t2
        lw    $t2, 224($a1)
        lb    $t3, 56($a2)
        madd  $t2, $t3
        lw    $t2, 228($a1)
        lb    $t3, 57($a2)
        madd  $t3, $t2
        lw    $t2, 232($a1)
        lb    $t3, 58($a2)
        madd  $t2, $t3
        lw    $t2, 236($a1)
        lb    $t3, 59($a2)
        madd  $t3, $t2
        lw    $t2, 240($a1)
        lb    $t3, 60($a2)
        madd  $t2, $t3
        lw    $t2, 244($a1)
        lb    $t3, 61($a2)
        madd  $t3, $t2
        lw    $t2, 248($a1)
        lb    $t3, 62($a2)
        madd  $t2, $t3
        lw    $t2, 252($a1)
        lb    $t3, 63($a2)
        madd  $t3, $t2
        mfhi  $s2
        mflo  $s3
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
        move  $a0, $s2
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
        move  $a0, $t0
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $t1
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $t2
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $t3
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 11
        li    $a0, '\n'
        syscall
        j     runC
        .text 0x00401f80               # run C crosses the page boundary at 0x00402000
runC:
        lw    $t0, 8($a1)
        lb    $t1, 3($a2)
        madd  $t0, $t1
        lw    $t0, 12($a1)
        lb    $t1, 4($a2)
        madd  $t1, $t0
        lw    $t0, 16($a1)
        lb    $t1, 5($a2)
        madd  $t0, $t1
        lw    $t0, 20($a1)
        lb    $t1, 6($a2)
        madd  $t1, $t0
        lw    $t0, 24($a1)
        lb    $t1, 7($a2)
        madd  $t0, $t1
        lw    $t0, 28($a1)
        lb    $t1, 8($a2)
        madd  $t1, $t0
        lw    $t0, 32($a1)
        lb    $t1, 9($a2)
        madd  $t0, $t1
        lw    $t0, 36($a1)
        lb    $t1, 10($a2)
        madd  $t1, $t0
        lw    $t0, 40($a1)
        lb    $t1, 11($a2)
        madd  $t0, $t1
        lw    $t0, 44($a1)
        lb    $t1, 12($a2)
        madd  $t1, $t0
        lw    $t0, 48($a1)
        lb    $t1, 13($a2)
        madd  $t0, $t1
        lw    $t0, 52($a1)
        lb    $t1, 14($a2)
        madd  $t1, $t0
        lw    $t0, 56($a1)
        lb    $t1, 15($a2)
        madd  $t0, $t1
        lw    $t0, 60($a1)
        lb    $t1, 16($a2)
        madd  $t1, $t0
        lw    $t0, 64($a1)
        lb    $t1, 17($a2)
        madd  $t0, $t1
        lw    $t0, 68($a1)
        lb    $t1, 18($a2)
        madd  $t1, $t0
        lw    $t0, 72($a1)
        lb    $t1, 19($a2)
        madd  $t0, $t1
        lw    $t0, 76($a1)
        lb    $t1, 20($a2)
        madd  $t1, $t0
        lw    $t0, 80($a1)
        lb    $t1, 21($a2)
        madd  $t0, $t1
        lw    $t0, 84($a1)
        lb    $t1, 22($a2)
        madd  $t1, $t0
        lw    $t0, 88($a1)
        lb    $t1, 23($a2)
        madd  $t0, $t1
        lw    $t0, 92($a1)
        lb    $t1, 24($a2)
        madd  $t1, $t0
        lw    $t0, 96($a1)
        lb    $t1, 25($a2)
        madd  $t0, $t1
        lw    $t0, 100($a1)
        lb    $t1, 26($a2)
        madd  $t1, $t0
        lw    $t0, 104($a1)
        lb    $t1, 27($a2)
        madd  $t0, $t1
        lw    $t0, 108($a1)
        lb    $t1, 28($a2)
        madd  $t1, $t0
        lw    $t0, 112($a1)
        lb    $t1, 29($a2)
        madd  $t0, $t1
        lw    $t0, 116($a1)
        lb    $t1, 30($a2)
        madd  $t1, $t0
        lw    $t0, 120($a1)
        lb    $t1, 31($a2)
        madd  $t0, $t1
        lw    $t0, 124($a1)
        lb    $t1, 32($a2)
        madd  $t1, $t0
        mfhi  $s4
        mflo  $s5
        li    $v0, 1
        move  $a0, $s4
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $s5
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $t0
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 1
        move  $a0, $t1
        syscall
        li    $v0, 11
        li    $a0, ' '
        syscall
        li    $v0, 11
        li    $a0, '\n'
        syscall
        li    $a3, -8
        lw    $t0, 0($a1)
        lb    $t1, 0($a3)
        mult  $t0, $t1
        lw    $t0, 4($a1)
        lb    $t1, 1($a3)
        madd  $t1, $t0
        lw    $t0, 8($a1)
        lb    $t1, 2($a3)
        madd  $t0, $t1
        lw    $t0, 12($a1)
        lb    $t1, 3($a3)
        madd  $t1, $t0
        lw    $t0, 16($a1)
        lb    $t1, 4($a3)
        madd  $t0, $t1
        lw    $t0, 20($a1)
        lb    $t1, 5($a3)
        madd  $t1, $t0
        lw    $t0, 24($a1)
        lb    $t1, 6($a3)
        madd  $t0, $t1
        lw    $t0, 28($a1)
        lb    $t1, 7($a3)
        madd  $t1, $t0
        lw    $t0, 32($a1)
        lb    $t1, 8($a3)
        madd  $t0, $t1
        lw    $t0, 36($a1)
        lb    $t1, 9($a3)
        madd  $t1, $t0
        lw    $t0, 40($a1)
        lb    $t1, 10($a3)
        madd  $t0, $t1
        lw    $t0, 44($a1)
        lb    $t1, 11($a3)
        madd  $t1, $t0
        lw    $t0, 48($a1)
        lb    $t1, 12($a3)
        madd  $t0, $t1
        lw    $t0, 52($a1)
        lb    $t1, 13($a3)
        madd  $t1, $t0
        lw    $t0, 56($a1)
        lb    $t1, 14($a3)
        madd  $t0, $t1
        lw    $t0, 60($a1)
        lb    $t1, 15($a3)
        madd  $t1, $t0
        lw    $t0, 64($a1)
        lb    $t1, 16($a3)
        madd  $t0, $t1
        lw    $t0, 68($a1)
        lb    $t1, 17($a3)
        madd  $t1, $t0
        lw    $t0, 72($a1)
        lb    $t1, 18($a3)
        madd  $t0, $t1
        lw    $t0, 76($a1)
        lb    $t1, 19($a3)
        madd  $t1, $t0
        li    $v0, 10
        syscall
