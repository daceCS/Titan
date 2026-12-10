# bitmap_buttons.asm: clickable buttons on the Bitmap Display.
# Tools > Bitmap Display: unit width 8, unit height 8, display 512 x 256,
# base address 0x10010000 (static data) -> 64 x 32 units.
# Left-click any of the three buttons to toggle it; right-click anywhere to reset.
#
# Bitmap click MMIO registers:
#   0xffff0020  ready  (bit 0 = 1 when a click is queued; write 0 to consume)
#   0xffff0024  unit X (0 .. cols-1)
#   0xffff0028  unit Y (0 .. rows-1)
#   0xffff002c  button (1 = left, 2 = right, 3 = middle)

        .data
frame:  .space 8192             # 64 * 32 words at 0x10010000
state:  .word 0, 0, 0           # 0 = off, 1 = on for buttons 0..2
dimcol: .word 0x004a1a1a, 0x001a4a24, 0x001a2e5a
oncol:  .word 0x00ef4444, 0x0022c55e, 0x003b82f6
msgbtn: .asciiz "Toggled button "
msgxy:  .asciiz " at ("
msgcom: .asciiz ", "
msgend: .asciiz ")\n"
msgrst: .asciiz "Reset buttons (right click)\n"

        .text
main:   li   $s0, 0xffff0020    # click MMIO base
        jal  clear_bg
        jal  draw_all

poll:   lw   $t0, 0($s0)        # ready?
        andi $t0, $t0, 1
        beqz $t0, poll

        lw   $t2, 4($s0)        # unit X
        lw   $t3, 8($s0)        # unit Y
        lw   $t1, 12($s0)       # button (1=left, 2=right, 3=middle)
        sw   $zero, 0($s0)      # consume the click

        beq  $t1, 2, do_reset   # right-click resets all buttons
        bne  $t1, 1, poll       # ignore middle clicks

        # Buttons occupy y in [10, 21] and x in:
        #   button 0: [4, 19], button 1: [24, 39], button 2: [44, 59]
        blt  $t3, 10, poll
        bgt  $t3, 21, poll

        li   $t4, 0
        blt  $t2, 4, poll
        ble  $t2, 19, hit
        li   $t4, 1
        blt  $t2, 24, poll
        ble  $t2, 39, hit
        li   $t4, 2
        blt  $t2, 44, poll
        bgt  $t2, 59, poll

hit:    move $s1, $t2           # preserve X, Y, button index across draw_all
        move $s2, $t3
        move $s3, $t4
        la   $t5, state
        sll  $t6, $s3, 2
        addu $t5, $t5, $t6
        lw   $t7, 0($t5)
        xori $t7, $t7, 1        # toggle button state
        sw   $t7, 0($t5)
        jal  draw_all

        # Log the click in Run I/O
        la   $a0, msgbtn
        li   $v0, 4
        syscall
        addiu $a0, $s3, 1
        li   $v0, 1
        syscall
        la   $a0, msgxy
        li   $v0, 4
        syscall
        move $a0, $s1
        li   $v0, 1
        syscall
        la   $a0, msgcom
        li   $v0, 4
        syscall
        move $a0, $s2
        li   $v0, 1
        syscall
        la   $a0, msgend
        li   $v0, 4
        syscall
        j    poll

do_reset:
        la   $t5, state
        sw   $zero, 0($t5)
        sw   $zero, 4($t5)
        sw   $zero, 8($t5)
        jal  draw_all
        la   $a0, msgrst
        li   $v0, 4
        syscall
        j    poll

# Fill background with dark slate (0x001e1e24).
clear_bg:
        la   $t0, frame
        li   $t1, 2048
        li   $t2, 0x001e1e24
bg_lp:  sw   $t2, 0($t0)
        addiu $t0, $t0, 4
        addiu $t1, $t1, -1
        bnez $t1, bg_lp
        jr   $ra

# Draw all three buttons according to `state`.
draw_all:
        addiu $sp, $sp, -16
        sw   $ra, 0($sp)
        sw   $s1, 4($sp)
        sw   $s2, 8($sp)
        sw   $s3, 12($sp)

        li   $s1, 0             # button index 0..2
        li   $s2, 4             # x0 = 4, 24, 44
btn_lp: sll  $t0, $s1, 2
        la   $t1, state
        addu $t1, $t1, $t0
        lw   $t2, 0($t1)
        beqz $t2, use_dim
        la   $t3, oncol
        j    got_col
use_dim:
        la   $t3, dimcol
got_col:
        addu $t3, $t3, $t0
        lw   $a3, 0($t3)        # color
        move $a0, $s2           # x0
        li   $a1, 10            # y0
        li   $a2, 16            # width (height = 12)
        jal  fill_rect
        addiu $s2, $s2, 20
        addiu $s1, $s1, 1
        blt  $s1, 3, btn_lp

        lw   $ra, 0($sp)
        lw   $s1, 4($sp)
        lw   $s2, 8($sp)
        lw   $s3, 12($sp)
        addiu $sp, $sp, 16
        jr   $ra

# fill_rect($a0=x0, $a1=y0, $a2=w, $a3=color) with fixed height 12 on 64-wide grid.
fill_rect:
        li   $t8, 0             # dy = 0..11
fr_y:   addu $t9, $a1, $t8      # y = y0 + dy
        sll  $t9, $t9, 6        # y * 64
        addu $t9, $t9, $a0      # y * 64 + x0
        sll  $t9, $t9, 2        # byte offset
        la   $t0, frame
        addu $t0, $t0, $t9
        move $t1, $a2           # remaining width
fr_x:   sw   $a3, 0($t0)
        addiu $t0, $t0, 4
        addiu $t1, $t1, -1
        bnez $t1, fr_x
        addiu $t8, $t8, 1
        blt  $t8, 12, fr_y
        jr   $ra
