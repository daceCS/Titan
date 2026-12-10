# camera.asm - a teachable image recognizer for the Titan Camera tool.
#
# Show the camera an object, type its class number in Run I/O and press Enter:
# the program learns that picture. Teach each class a few times (different
# angles, distances), then it names whatever it sees, live.
#
# How it works: each frame is cut into an 8 x 8 grid and the average red, green
# and blue of every cell make a 192-number "fingerprint". Teaching stores the
# fingerprint with its class; recognizing finds the stored fingerprint closest
# to the current one (nearest neighbour, sum of absolute differences).
#
# Setup:
#   1. Tools > Camera: Start camera (or "Use an image..."), frame size 64 x 64.
#   2. Tools > Bitmap Display (optional, to watch): unit width/height 4,
#      display 256 x 256, base 0x10010000. A coloured bar shows the class.
#   3. Assemble and Run. Name your classes, then teach with 1-4 + Enter.
#      r + Enter forgets everything, q + Enter quits.
#
# Camera MMIO registers:
#   0xffff0030  control: reading it copies a new frame (if any) to the frame
#               address and returns bit 0 = 1; bit 1 = 1 while streaming
#   0xffff0034  frame width      0xffff0038  frame height
#   0xffff003c  frame address (default 0x10010000)

        .eqv CAM_CTRL  0xffff0030
        .eqv CAM_W     0xffff0034
        .eqv CAM_H     0xffff0038
        .eqv CAM_ADDR  0xffff003c
        .eqv KBD_CTRL  0xffff0000
        .eqv KBD_DATA  0xffff0004
        .eqv GRID      8
        .eqv NFEAT     192           # GRID * GRID * 3
        .eqv FEATBYTES 768           # NFEAT * 4
        .eqv MAXSAMP   64
        .eqv MAXPIX    262144        # 512 x 512

        .data
frame:    .space 1048576             # first in .data, so it sits at 0x10010000
feat:     .space FEATBYTES           # fingerprint of the current frame
samples:  .space 49152               # MAXSAMP fingerprints
slabel:   .space 256                 # class of each sample
nsamp:    .word 0
nclass:   .word 0
names:    .word 0, 0, 0, 0           # pointers to the class names
namebuf:  .space 128                 # 4 x 32 bytes typed by the user
colors:   .word 0x00ff3030, 0x0030e040, 0x003070ff, 0x00ffd020

def1:     .asciiz "class 1"
def2:     .asciiz "class 2"
def3:     .asciiz "class 3"
def4:     .asciiz "class 4"
s_title:  .asciiz "=== Titan image recognizer ===\nName up to 4 things to recognize (press Enter on an empty line to finish).\n"
s_name1:  .asciiz "Name of class "
s_name2:  .asciiz ": "
s_help1:  .asciiz "\nOpen Tools > Camera and press Start camera (64 x 64 frames).\nTo watch: Tools > Bitmap Display, unit 4 x 4, display 256 x 256, base 0x10010000.\nTeach: hold up a thing, type its number (1-"
s_help2:  .asciiz ") and press Enter. r = forget all, q = quit.\n\n"
s_wait:   .asciiz "Waiting for the camera...\n"
s_live:   .asciiz "Camera is live. Teach me something!\n"
s_learn1: .asciiz "Learned sample #"
s_learn2: .asciiz " of "
s_full:   .asciiz "Memory full (64 samples). Type r to start over.\n"
s_forget: .asciiz "Forgot everything.\n"
s_big:    .asciiz "Frame too large or too small: use 8 x 8 up to 512 x 512.\n"
s_see:    .asciiz "I see: "
s_dist1:  .asciiz "   (distance "
s_dist2:  .asciiz ")\n"
s_bye:    .asciiz "Bye!\n"
s_nl:     .asciiz "\n"

        .text
        .globl main
main:
        li   $v0, 4
        la   $a0, s_title
        syscall
        jal  ask_names

        la   $t0, frame               # deliver frames into our buffer
        sw   $t0, CAM_ADDR

        li   $v0, 4
        la   $a0, s_help1
        syscall
        li   $v0, 1
        lw   $a0, nclass
        syscall
        li   $v0, 4
        la   $a0, s_help2
        syscall

        li   $s5, -1                  # class to teach on the next frame (-1 = none)
        li   $s6, -2                  # last class printed (-2 = none yet)
        li   $s7, 0                   # 0 = waiting message not shown, 1 = shown, 2 = live

loop:
        # ---- keys typed in Run I/O (or the Keyboard MMIO tool)
keys:   lw   $t0, KBD_CTRL
        andi $t0, $t0, 1
        beqz $t0, frame_check
        lw   $t1, KBD_DATA
        li   $t2, 'q'
        beq  $t1, $t2, quit
        li   $t2, 'r'
        bne  $t1, $t2, key_num
        sw   $zero, nsamp
        li   $s6, -2
        li   $v0, 4
        la   $a0, s_forget
        syscall
        j    keys
key_num:
        addi $t1, $t1, -49            # '1' -> 0
        bltz $t1, keys
        lw   $t2, nclass
        bge  $t1, $t2, keys
        move $s5, $t1
        j    keys

        # ---- a new camera frame?
frame_check:
        lw   $t0, CAM_CTRL
        andi $t1, $t0, 1
        bnez $t1, got_frame
        andi $t1, $t0, 2
        bnez $t1, idle
        bnez $s7, idle
        li   $s7, 1
        li   $v0, 4
        la   $a0, s_wait
        syscall
idle:   j    loop                     # keep polling (MMIO style)

got_frame:
        li   $t0, 2
        beq  $s7, $t0, sized
        li   $s7, 2
        li   $v0, 4
        la   $a0, s_live
        syscall
sized:  lw   $s0, CAM_W
        lw   $s1, CAM_H
        li   $t0, GRID
        blt  $s0, $t0, too_big
        blt  $s1, $t0, too_big
        mul  $t0, $s0, $s1
        li   $t1, MAXPIX
        bgt  $t0, $t1, too_big

        jal  features
        bltz $s5, recognize
        jal  teach
        li   $s5, -1
recognize:
        lw   $t0, nsamp
        beqz $t0, loop
        jal  classify                 # $v0 = class, $v1 = distance
        move $a0, $v0
        jal  draw_bar
        beq  $v0, $s6, loop
        move $s6, $v0
        move $t8, $v0
        move $t9, $v1
        li   $v0, 4
        la   $a0, s_see
        syscall
        sll  $t0, $t8, 2
        lw   $a0, names($t0)
        syscall
        la   $a0, s_dist1
        syscall
        li   $v0, 1
        move $a0, $t9
        syscall
        li   $v0, 4
        la   $a0, s_dist2
        syscall
        j    loop

too_big:
        li   $v0, 4
        la   $a0, s_big
        syscall
tb_wait:
        lw   $t0, CAM_W                # wait until the frame size changes
        bne  $t0, $s0, loop
        lw   $t0, CAM_H
        bne  $t0, $s1, loop
        lw   $t0, KBD_CTRL
        andi $t0, $t0, 1
        bnez $t0, loop
        j    tb_wait

quit:   li   $v0, 4
        la   $a0, s_bye
        syscall
        li   $v0, 10
        syscall

# ---------------------------------------------------------------------------
# ask_names: reads up to 4 class names; none typed = 4 default names.
ask_names:
        li   $s0, 0                   # class index
an_loop:
        li   $v0, 4
        la   $a0, s_name1
        syscall
        li   $v0, 1
        addi $a0, $s0, 1
        syscall
        li   $v0, 4
        la   $a0, s_name2
        syscall
        la   $a0, namebuf
        sll  $t0, $s0, 5
        add  $a0, $a0, $t0
        move $t3, $a0
        li   $a1, 32
        li   $v0, 8
        syscall
        move $t1, $t3                 # cut the newline
an_strip:
        lb   $t2, 0($t1)
        beqz $t2, an_stripped
        li   $t4, 10
        beq  $t2, $t4, an_cut
        li   $t4, 13
        beq  $t2, $t4, an_cut
        addi $t1, $t1, 1
        j    an_strip
an_cut: sb   $zero, 0($t1)
an_stripped:
        lb   $t2, 0($t3)
        beqz $t2, an_done             # empty line: stop
        sll  $t0, $s0, 2
        sw   $t3, names($t0)
        addi $s0, $s0, 1
        li   $t0, 4
        blt  $s0, $t0, an_loop
an_done:
        bnez $s0, an_ok
        la   $t0, def1                # nothing typed: four default names
        sw   $t0, names
        la   $t0, def2
        sw   $t0, names+4
        la   $t0, def3
        sw   $t0, names+8
        la   $t0, def4
        sw   $t0, names+12
        li   $s0, 4
an_ok:  sw   $s0, nclass
        jr   $ra

# ---------------------------------------------------------------------------
# features: average R, G, B of each cell of a GRID x GRID grid -> feat.
# Uses $s0 = width, $s1 = height (kept).
features:
        srl  $s2, $s0, 3              # cell width  (GRID = 8)
        srl  $s3, $s1, 3              # cell height
        mul  $s4, $s2, $s3            # pixels per cell
        la   $t9, feat
        li   $t0, 0                   # cy
f_cy:   li   $t1, 0                   # cx
f_cx:   li   $t5, 0                   # red sum
        li   $t6, 0                   # green sum
        li   $t7, 0                   # blue sum
        mul  $t2, $t0, $s3            # y = cy * cellH
        li   $t3, 0                   # row within the cell
f_row:  add  $t4, $t2, $t3            # y
        mul  $t4, $t4, $s0            # y * W
        mul  $t8, $t1, $s2            # cx * cellW
        add  $t4, $t4, $t8
        sll  $t4, $t4, 2
        la   $t8, frame
        add  $t4, $t4, $t8            # address of the row's first pixel
        move $a2, $s2                 # pixels left in this row of the cell
f_px:   lw   $a3, 0($t4)
        srl  $a1, $a3, 16
        andi $a1, $a1, 0xff
        add  $t5, $t5, $a1
        srl  $a1, $a3, 8
        andi $a1, $a1, 0xff
        add  $t6, $t6, $a1
        andi $a1, $a3, 0xff
        add  $t7, $t7, $a1
        addi $t4, $t4, 4
        addi $a2, $a2, -1
        bnez $a2, f_px
        addi $t3, $t3, 1
        blt  $t3, $s3, f_row
        div  $t5, $t5, $s4
        div  $t6, $t6, $s4
        div  $t7, $t7, $s4
        sw   $t5, 0($t9)
        sw   $t6, 4($t9)
        sw   $t7, 8($t9)
        addi $t9, $t9, 12
        addi $t1, $t1, 1
        li   $t8, GRID
        blt  $t1, $t8, f_cx
        addi $t0, $t0, 1
        blt  $t0, $t8, f_cy
        jr   $ra

# ---------------------------------------------------------------------------
# teach: stores feat as a sample of class $s5.
teach:
        lw   $t0, nsamp
        li   $t1, MAXSAMP
        blt  $t0, $t1, t_room
        li   $v0, 4
        la   $a0, s_full
        syscall
        jr   $ra
t_room: li   $t1, FEATBYTES
        mul  $t1, $t0, $t1
        la   $t2, samples
        add  $t2, $t2, $t1            # destination
        la   $t3, feat
        li   $t4, NFEAT
t_copy: lw   $t5, 0($t3)
        sw   $t5, 0($t2)
        addi $t3, $t3, 4
        addi $t2, $t2, 4
        addi $t4, $t4, -1
        bnez $t4, t_copy
        sll  $t1, $t0, 2
        sw   $s5, slabel($t1)
        addi $t0, $t0, 1
        sw   $t0, nsamp
        li   $s6, -2                  # print the next result again
        li   $v0, 4
        la   $a0, s_learn1
        syscall
        li   $v0, 1
        move $a0, $t0
        syscall
        li   $v0, 4
        la   $a0, s_learn2
        syscall
        sll  $t1, $s5, 2
        lw   $a0, names($t1)
        syscall
        la   $a0, s_nl
        syscall
        jr   $ra

# ---------------------------------------------------------------------------
# classify: nearest stored sample to feat. Returns $v0 = class, $v1 = distance.
classify:
        li   $v1, 0x7fffffff
        li   $v0, 0
        lw   $t0, nsamp
        li   $t1, 0                   # sample index
        la   $t2, samples
c_samp: la   $t3, feat
        li   $t4, NFEAT
        li   $t5, 0                   # distance
c_feat: lw   $t6, 0($t2)
        lw   $t7, 0($t3)
        sub  $t6, $t6, $t7
        bgez $t6, c_pos
        sub  $t6, $zero, $t6
c_pos:  add  $t5, $t5, $t6
        addi $t2, $t2, 4
        addi $t3, $t3, 4
        addi $t4, $t4, -1
        bnez $t4, c_feat
        bge  $t5, $v1, c_next
        move $v1, $t5
        sll  $t6, $t1, 2
        lw   $v0, slabel($t6)
c_next: addi $t1, $t1, 1
        blt  $t1, $t0, c_samp
        jr   $ra

# ---------------------------------------------------------------------------
# draw_bar: paints the bottom eighth of the frame in the colour of class $a0
# (shows on the Bitmap Display). Keeps $v0 and $v1.
draw_bar:
        sll  $t0, $a0, 2
        lw   $t0, colors($t0)
        srl  $t1, $s1, 3              # bar height
        sub  $t2, $s1, $t1            # first bar row
        mul  $t2, $t2, $s0
        sll  $t2, $t2, 2
        la   $t3, frame
        add  $t2, $t2, $t3            # first bar pixel
        mul  $t4, $t1, $s0            # pixels in the bar
d_px:   sw   $t0, 0($t2)
        addi $t2, $t2, 4
        addi $t4, $t4, -1
        bnez $t4, d_px
        jr   $ra
