# keypad.asm: Digital Lab Sim demo. Click a key on the hex keypad and its digit
# appears on the right display; the left display counts presses (0-f).
# Tools > Digital Lab Sim, then Run. The program runs until you stop it.
        .data
digits: .byte 0x3f,0x06,0x5b,0x4f,0x66,0x6d,0x7d,0x07,0x7f,0x6f,0x77,0x7c,0x39,0x5e,0x79,0x71
        .text
main:   li   $s0, 0xffff0010    # right display; left is 0xffff0011
        la   $s1, digits
        li   $s2, -1            # last key seen
        li   $s3, 0             # presses
        lb   $t0, 0($s1)
        sb   $t0, 0($s0)        # show 0 0
        sb   $t0, 1($s0)
scan:   li   $t1, 0             # row index
        li   $t2, 1             # row mask
next:   sb   $t2, 2($s0)        # select the row: 0xffff0012
        lbu  $t3, 4($s0)        # key code:       0xffff0014
        bnez $t3, found
        addiu $t1, $t1, 1
        sll  $t2, $t2, 1
        blt  $t1, 4, next
        li   $s2, -1            # no key down
        j    scan
found:  srl  $t4, $t3, 4        # column bit
        li   $t5, 0
colix:  srl  $t4, $t4, 1
        beqz $t4, gotcol
        addiu $t5, $t5, 1
        j    colix
gotcol: sll  $t6, $t1, 2
        addu $t6, $t6, $t5      # key = row * 4 + column
        beq  $t6, $s2, scan     # still the same press
        move $s2, $t6
        addu $t7, $s1, $t6
        lbu  $t7, 0($t7)
        sb   $t7, 0($s0)        # right: the key
        addiu $s3, $s3, 1
        andi $s3, $s3, 15
        addu $t7, $s1, $s3
        lbu  $t7, 0($t7)
        sb   $t7, 1($s0)        # left: presses
        j    scan
