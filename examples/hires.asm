# hires.asm: draws a 2048 x 1024 gradient (2 million pixels) at the heap base 0x10040000.
# Tools > Bitmap Display: unit width 1, unit height 1, display 2048 x 1024, base address 0x10040000 (heap).
        .text
main:   li   $s0, 0x10040000
        li   $t1, 0            # y
row:    li   $t0, 0            # x
col:    srl  $t2, $t0, 3       # red   = x/8  (0..255)
        sll  $t2, $t2, 16
        srl  $t3, $t1, 2       # green = y/4  (0..255)
        sll  $t3, $t3, 8
        or   $t2, $t2, $t3
        xor  $t4, $t0, $t1
        andi $t4, $t4, 0x40
        sll  $t4, $t4, 1
        or   $t2, $t2, $t4
        sw   $t2, 0($s0)
        addiu $s0, $s0, 4
        addiu $t0, $t0, 1
        blt  $t0, 2048, col
        addiu $t1, $t1, 1
        blt  $t1, 1024, row
        li   $v0, 10
        syscall
