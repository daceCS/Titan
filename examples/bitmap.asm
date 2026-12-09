# bitmap.asm: draws a color gradient for the Bitmap Display tool.
# Tools > Bitmap Display: unit width 8, unit height 8, display 512 x 256,
# base address 0x10010000 (static data). That is 64 x 32 units, one word each
# (0x00RRGGBB), row by row.
        .data
frame:  .space 8192             # 64 * 32 words
        .text
main:   la   $s0, frame
        li   $t1, 0             # y
row:    li   $t0, 0             # x
col:    sll  $t2, $t0, 18       # red   = x * 4
        sll  $t3, $t1, 11       # green = y * 8
        or   $t2, $t2, $t3
        ori  $t2, $t2, 0x80     # blue  = 128
        sw   $t2, 0($s0)
        addiu $s0, $s0, 4
        addiu $t0, $t0, 1
        blt  $t0, 64, col
        addiu $t1, $t1, 1
        blt  $t1, 32, row
        li   $v0, 10
        syscall
