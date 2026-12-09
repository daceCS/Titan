# person_detect_box.asm - person detection with a box drawn around the person.
#
# Same neural network as person_detect.asm (TensorFlow Lite Micro's int8 MobileNet V1
# 0.25 person-detection model, 96 x 96 grayscale, computed in MIPS integer arithmetic).
# The model only says "person / no person" for a whole picture, it does not locate
# anything. So each camera frame is analysed NWIN times: once whole, and once for each
# of four overlapping crops (2/3 of the frame, in the corners). The best-scoring crop
# is where the person most likely is: if its score is 50% or more, a yellow square is
# drawn around it on the Bitmap Display. It is a rough box, not a true detector.
# It is NWIN times slower than person_detect.asm per frame.
#
# Setup:
#   1. person_detect.bin (the weights, made by tools/export_person_detect.py) must be in
#      the open folder.
#   2. Untick "backstep" in the toolbar: the program then runs at full speed.
#   3. Tools > Camera: Start camera, frame size 96 x 96 (others work too).
#   4. Tools > Bitmap Display: unit 4 x 4, display 384 x 384 (96 x 96 frames),
#      base 0x10010000. It shows the camera picture, the yellow box, and a bar at the
#      bottom with the person score: green = person, red = no person.
#   5. Assemble and Run.
#
# Program arguments (optional): <image.raw> [<model.bin>]. With an image (96 x 96 bytes,
# grayscale) it classifies that picture once and prints the two raw outputs (logits).
#
# The layers in person_detect.bin are of three kinds: 1 = convolution, 2 = depthwise
# convolution, 3 = average pooling. Each convolution adds up (input + input offset) *
# weight over its window, then scales the 32-bit sum back to 8 bits with a per-channel
# fixed-point multiplier (mbqm), adds the output offset and clamps (ReLU6).

        .eqv CAM_CTRL  0xffff0030
        .eqv CAM_W     0xffff0034
        .eqv CAM_H     0xffff0038
        .eqv CAM_ADDR  0xffff003c
        .eqv MODELMAX  524288
        .eqv SIDE      96
        .eqv NWIN      5              # windows per frame: 1 whole + 4 corner crops
        .eqv BOXCOLOR  0x00ffe020
        .eqv BOXTHICK  2

        .data
frame:    .space 1048576             # what the Bitmap Display shows (0x10010000)
camframe: .space 1048576             # where the camera delivers frames

# the current layer, copied from the model file (18 words, in file order)
L_type:   .word 0
L_inH:    .word 0
L_inW:    .word 0
L_inC:    .word 0
L_outH:   .word 0
L_outW:   .word 0
L_outC:   .word 0
L_kH:     .word 0
L_kW:     .word 0
L_sH:     .word 0
L_sW:     .word 0
L_padT:   .word 0
L_padL:   .word 0
L_inOff:  .word 0
L_outOff: .word 0
L_actMin: .word 0
L_actMax: .word 0
L_dm:     .word 0

c_in:     .word 0                    # input activations (int8)
c_out:    .word 0                    # output activations (int8)
c_bias:   .word 0
c_mult:   .word 0
c_shift:  .word 0
c_w:      .word 0
c_wstride: .word 0                   # weight bytes per output channel (convolution)

model:    .word 0                    # the model file in memory
nlayers:  .word 0
arena:    .word 0                    # bytes per activation buffer
pixoff:   .word 0                    # input = pixel + pixoff
arenaA:   .word 0
arenaB:   .word 0
logit0:   .word 0
logit1:   .word 0
lastyes:  .word -1                   # last answer printed (1 person, 0 not, -1 none)
timed:    .word 0

# the camera area being analysed (in camera pixels), and the best one found so far
crop_x:   .word 0
crop_y:   .word 0
crop_w:   .word 0
crop_h:   .word 0
box_x:    .word 0
box_y:    .word 0
box_w:    .word 0
box_h:    .word 0

f_one:    .float 1.0
f_1024:   .float 1024.0
f_100:    .float 100.0
f_half:   .float 0.5
f_lim:    .float 20.0

modelname: .asciiz "person_detect.bin"
modelalt: .asciiz "examples/person_detect.bin"   # when the open folder is the Titan project
s_load:   .asciiz "Loading "
s_loaded: .asciiz "Model loaded: "
s_layers: .asciiz " layers, "
s_bytes:  .asciiz " bytes\n"
s_nofile: .asciiz "Cannot open the model file. Put person_detect.bin in the open folder (File > Open Folder... shows which one), or in an examples folder inside it.\n"
s_badmod: .asciiz "That file is not a person-detection model (bad header).\n"
s_noimg:  .asciiz "Cannot open the image file.\n"
s_logits: .asciiz "logits: "
s_sp:     .asciiz " "
s_nl:     .asciiz "\n"
s_score:  .asciiz "person score: "
s_pct:    .asciiz "%\n"
s_cam:    .asciiz "Open Tools > Camera and press Start camera (96 x 96 frames work best).\nUntick backstep for full speed.\n"
s_wait:   .asciiz "Waiting for the camera...\n"
s_yes:    .asciiz "PERSON detected  ("
s_no:     .asciiz "no person        ("
s_close:  .asciiz "%)\n"
s_time1:  .asciiz "One frame (all windows) takes "
s_time2:  .asciiz " ms.\n"

        .text
        .globl main
main:
        move $s0, $a0                 # argc
        move $s1, $a1                 # argv
        la   $s2, modelname
        li   $t0, 2
        blt  $s0, $t0, m_load
        lw   $s2, 4($s1)              # second argument: model path
m_load: move $a0, $s2
        jal  load_model

        blez $s0, camera_mode
        lw   $a0, 0($s1)              # first argument: a 96 x 96 raw image
        jal  load_image
        jal  infer
        li   $v0, 4
        la   $a0, s_logits
        syscall
        li   $v0, 1
        lw   $a0, logit0
        syscall
        li   $v0, 4
        la   $a0, s_sp
        syscall
        li   $v0, 1
        lw   $a0, logit1
        syscall
        li   $v0, 4
        la   $a0, s_nl
        syscall
        jal  score
        move $t0, $v0
        li   $v0, 4
        la   $a0, s_score
        syscall
        li   $v0, 1
        move $a0, $t0
        syscall
        li   $v0, 4
        la   $a0, s_pct
        syscall
        li   $v0, 10
        syscall

# ---------------------------------------------------------------------------
camera_mode:
        la   $t0, camframe
        sw   $t0, CAM_ADDR
        li   $v0, 4
        la   $a0, s_cam
        syscall
        li   $s3, 0                   # waiting message shown
cm_loop:
        lw   $t0, CAM_CTRL
        andi $t1, $t0, 1
        bnez $t1, cm_frame
        andi $t1, $t0, 2
        bnez $t1, cm_loop
        bnez $s3, cm_loop
        li   $s3, 1
        li   $v0, 4
        la   $a0, s_wait
        syscall
        j    cm_loop
cm_frame:
        li   $v0, 30
        syscall
        move $s4, $a0                 # start time (ms)
        li   $s6, 0                   # window number
        li   $s5, -1                  # best person percent so far
cm_win:
        move $a0, $s6
        jal  set_window               # crop_* = this window
        jal  frame_to_input
        jal  infer
        jal  score
        ble  $v0, $s5, cm_next        # not better than the best so far
        move $s5, $v0
        lw   $t0, crop_x              # remember this window as the box
        sw   $t0, box_x
        lw   $t0, crop_y
        sw   $t0, box_y
        lw   $t0, crop_w
        sw   $t0, box_w
        lw   $t0, crop_h
        sw   $t0, box_h
cm_next:
        addiu $s6, $s6, 1
        li   $t0, NWIN
        blt  $s6, $t0, cm_win
        jal  draw_score
        slti $t0, $s5, 50
        bnez $t0, cm_nobox
        jal  draw_box                 # person: square around the best window
cm_nobox:
        lw   $t0, timed
        bnez $t0, cm_report
        li   $t0, 1
        sw   $t0, timed
        li   $v0, 30
        syscall
        subu $t0, $a0, $s4
        li   $v0, 4
        la   $a0, s_time1
        syscall
        li   $v0, 1
        move $a0, $t0
        syscall
        li   $v0, 4
        la   $a0, s_time2
        syscall
cm_report:
        slti $t0, $s5, 50
        xori $t0, $t0, 1              # 1 = person
        lw   $t1, lastyes
        beq  $t0, $t1, cm_loop
        sw   $t0, lastyes
        li   $v0, 4
        la   $a0, s_yes
        bnez $t0, cm_print
        la   $a0, s_no
cm_print:
        syscall
        li   $v0, 1
        move $a0, $s5
        syscall
        li   $v0, 4
        la   $a0, s_close
        syscall
        j    cm_loop

# ---------------------------------------------------------------------------
# set_window($a0 = n): sets crop_x/y/w/h (camera pixels).
#   0     = the whole frame
#   1 - 4 = a crop of 2/3 of the width and height: top-left, top-right,
#           bottom-left, bottom-right
set_window:
        lw   $t8, CAM_W
        lw   $t9, CAM_H
        bnez $a0, sw_sub
        sw   $zero, crop_x
        sw   $zero, crop_y
        sw   $t8, crop_w
        sw   $t9, crop_h
        jr   $ra
sw_sub: li   $t1, 3
        sll  $t0, $t8, 1
        divu $t0, $t1
        mflo $t0                      # 2 W / 3
        sw   $t0, crop_w
        sll  $t0, $t9, 1
        divu $t0, $t1
        mflo $t0                      # 2 H / 3
        sw   $t0, crop_h
        divu $t8, $t1
        mflo $t2                      # W / 3
        divu $t9, $t1
        mflo $t3                      # H / 3
        addiu $t4, $a0, -1            # 0 - 3
        andi $t5, $t4, 1              # right half?
        mul  $t5, $t5, $t2
        sw   $t5, crop_x
        srl  $t5, $t4, 1              # bottom half?
        mul  $t5, $t5, $t3
        sw   $t5, crop_y
        jr   $ra

# ---------------------------------------------------------------------------
# load_model($a0 = path): reads the file, checks the header, allocates the arenas.
load_model:
        move $t9, $a0
        li   $v0, 4
        la   $a0, s_load
        syscall
        move $a0, $t9
        syscall
        la   $a0, s_nl
        syscall
        move $a0, $t9
        li   $a1, 0
        li   $a2, 0
        li   $v0, 13
        syscall
        bgez $v0, lm_open
        la   $a0, modelalt            # not found: try examples/person_detect.bin
        li   $a1, 0
        li   $a2, 0
        li   $v0, 13
        syscall
        bltz $v0, lm_nofile
lm_open:
        move $t8, $v0                 # fd
        li   $a0, MODELMAX
        li   $v0, 9
        syscall
        sw   $v0, model
        move $a0, $t8
        move $a1, $v0
        li   $a2, MODELMAX
        li   $v0, 14
        syscall
        move $t7, $v0                 # bytes read
        move $a0, $t8
        li   $v0, 16
        syscall
        lw   $t0, model
        lw   $t1, 0($t0)
        li   $t2, 0x54454450          # "PDET"
        bne  $t1, $t2, lm_bad
        lw   $t1, 4($t0)
        li   $t2, 1
        bne  $t1, $t2, lm_bad
        lw   $t1, 8($t0)
        sw   $t1, nlayers
        lw   $t1, 24($t0)
        sw   $t1, pixoff
        lw   $t1, 28($t0)
        sw   $t1, arena
        lw   $t1, 12($t0)             # input must be 96 x 96 x 1
        li   $t2, SIDE
        bne  $t1, $t2, lm_bad
        lw   $a0, arena
        li   $v0, 9
        syscall
        sw   $v0, arenaA
        lw   $a0, arena
        li   $v0, 9
        syscall
        sw   $v0, arenaB
        li   $v0, 4
        la   $a0, s_loaded
        syscall
        li   $v0, 1
        lw   $a0, nlayers
        syscall
        li   $v0, 4
        la   $a0, s_layers
        syscall
        li   $v0, 1
        move $a0, $t7
        syscall
        li   $v0, 4
        la   $a0, s_bytes
        syscall
        jr   $ra
lm_nofile:
        la   $a0, s_nofile
        j    die
lm_bad: la   $a0, s_badmod
die:    li   $v0, 4
        syscall
        li   $v0, 10
        syscall

# load_image($a0 = path): 96 x 96 grayscale bytes -> arenaA as int8.
load_image:
        li   $a1, 0
        li   $a2, 0
        li   $v0, 13
        syscall
        bltz $v0, li_bad
        move $t8, $v0
        move $a0, $v0
        lw   $a1, arenaB              # scratch
        li   $a2, 9216
        li   $v0, 14
        syscall
        move $a0, $t8
        li   $v0, 16
        syscall
        lw   $t0, arenaB
        lw   $t1, arenaA
        lw   $t3, pixoff
        li   $t2, 9216
li_px:  lbu  $t4, 0($t0)
        addu $t4, $t4, $t3
        sb   $t4, 0($t1)
        addiu $t0, $t0, 1
        addiu $t1, $t1, 1
        addiu $t2, $t2, -1
        bnez $t2, li_px
        jr   $ra
li_bad: la   $a0, s_noimg
        j    die

# frame_to_input: the camera area crop_x/y/w/h (any size) -> 96 x 96 gray int8 in
# arenaA (nearest neighbour; gray = (77 R + 150 G + 29 B) / 256).
frame_to_input:
        lw   $t8, CAM_W               # row length of the camera frame
        lw   $t7, arenaA
        lw   $t6, pixoff
        li   $t0, 0                   # y
fi_y:   lw   $t9, crop_h
        mul  $t2, $t0, $t9
        li   $t3, SIDE
        divu $t2, $t3                 # sy = crop_y + y * crop_h / 96
        mflo $t2
        lw   $t3, crop_y
        addu $t2, $t2, $t3
        mul  $t2, $t2, $t8            # sy * W
        li   $t1, 0                   # x
fi_x:   lw   $t9, crop_w
        mul  $t3, $t1, $t9
        li   $t4, SIDE
        divu $t3, $t4                 # sx = crop_x + x * crop_w / 96
        mflo $t3
        lw   $t4, crop_x
        addu $t3, $t3, $t4
        addu $t3, $t3, $t2
        sll  $t3, $t3, 2
        la   $t4, camframe
        addu $t3, $t3, $t4
        lw   $t3, 0($t3)              # 0x00RRGGBB
        srl  $t4, $t3, 16
        andi $t4, $t4, 0xff
        li   $t5, 77
        mul  $t4, $t4, $t5
        srl  $t5, $t3, 8
        andi $t5, $t5, 0xff
        li   $a0, 150
        mul  $t5, $t5, $a0
        addu $t4, $t4, $t5
        andi $t5, $t3, 0xff
        li   $a0, 29
        mul  $t5, $t5, $a0
        addu $t4, $t4, $t5
        srl  $t4, $t4, 8
        addu $t4, $t4, $t6
        sb   $t4, 0($t7)
        addiu $t7, $t7, 1
        addiu $t1, $t1, 1
        li   $t3, SIDE
        blt  $t1, $t3, fi_x
        addiu $t0, $t0, 1
        blt  $t0, $t3, fi_y
        jr   $ra

# score: $v0 = person probability in percent, from the two logits
# (softmax of two classes = sigmoid of their difference).
score:
        lw   $t0, logit1
        lw   $t1, logit0
        subu $t0, $t0, $t1
        mtc1 $t0, $f0
        cvt.s.w $f0, $f0
        lw   $t1, model
        l.s  $f1, 32($t1)             # logits scale
        mul.s $f0, $f0, $f1           # d = (l1 - l0) * scale
        neg.s $f0, $f0                # x = -d, clamped to [-20, 20]
        l.s  $f2, f_lim
        c.lt.s $f2, $f0
        bc1f sc_hi
        mov.s $f0, $f2
sc_hi:  neg.s $f3, $f2
        c.lt.s $f0, $f3
        bc1f sc_exp
        mov.s $f0, $f3
sc_exp: l.s  $f4, f_1024              # exp(x) ~ (1 + x/1024)^1024
        div.s $f0, $f0, $f4
        l.s  $f5, f_one
        add.s $f0, $f0, $f5
        li   $t0, 10
sc_sq:  mul.s $f0, $f0, $f0
        addiu $t0, $t0, -1
        bnez $t0, sc_sq
        add.s $f0, $f0, $f5           # p = 1 / (1 + exp(-d))
        div.s $f0, $f5, $f0
        l.s  $f6, f_100
        mul.s $f0, $f0, $f6
        l.s  $f6, f_half
        add.s $f0, $f0, $f6
        trunc.w.s $f0, $f0
        mfc1 $v0, $f0
        jr   $ra

# draw_score: copies the analysed frame to the display and draws a bar across its
# bottom, $s5 percent long (green for a person, red otherwise) on dark grey.
draw_score:
        lw   $t8, CAM_W
        lw   $t9, CAM_H
        mul  $t0, $t8, $t9
        la   $t1, camframe
        la   $t2, frame
ds_copy:
        lw   $t3, 0($t1)
        sw   $t3, 0($t2)
        addiu $t1, $t1, 4
        addiu $t2, $t2, 4
        addiu $t0, $t0, -1
        bnez $t0, ds_copy
        li   $t0, 0x0030d050
        slti $t1, $s5, 50
        beqz $t1, ds_col
        li   $t0, 0x00e03030
ds_col: mul  $t2, $t8, $s5
        li   $t3, 100
        divu $t2, $t3
        mflo $t2                      # bar length in pixels
        srl  $t3, $t9, 3              # bar height
        subu $t4, $t9, $t3            # first row
        mul  $t4, $t4, $t8
        sll  $t4, $t4, 2
        la   $t5, frame
        addu $t4, $t4, $t5
ds_row: li   $t5, 0                   # x
ds_px:  move $t6, $t0
        blt  $t5, $t2, ds_put
        li   $t6, 0x00202020
ds_put: sw   $t6, 0($t4)
        addiu $t4, $t4, 4
        addiu $t5, $t5, 1
        blt  $t5, $t8, ds_px
        addiu $t3, $t3, -1
        bnez $t3, ds_row
        jr   $ra

# draw_box: outlines the rectangle box_x/y/w/h on the display, BOXTHICK pixels thick.
draw_box:
        addiu $sp, $sp, -4
        sw   $ra, 0($sp)
        li   $v1, BOXCOLOR
        lw   $a0, box_x               # top edge
        lw   $a1, box_y
        lw   $a2, box_w
        li   $a3, BOXTHICK
        jal  fill_box
        lw   $a0, box_x               # bottom edge
        lw   $a1, box_y
        lw   $t0, box_h
        addu $a1, $a1, $t0
        addiu $a1, $a1, -BOXTHICK
        lw   $a2, box_w
        li   $a3, BOXTHICK
        jal  fill_box
        lw   $a0, box_x               # left edge
        lw   $a1, box_y
        li   $a2, BOXTHICK
        lw   $a3, box_h
        jal  fill_box
        lw   $a0, box_x               # right edge
        lw   $t0, box_w
        addu $a0, $a0, $t0
        addiu $a0, $a0, -BOXTHICK
        lw   $a1, box_y
        li   $a2, BOXTHICK
        lw   $a3, box_h
        jal  fill_box
        lw   $ra, 0($sp)
        addiu $sp, $sp, 4
        jr   $ra

# fill_box: fills the rectangle x = $a0, y = $a1, width $a2, height $a3 of the display
# (rows are CAM_W pixels long) with colour $v1. Uses $t0-$t2, $t8.
fill_box:
        lw   $t8, CAM_W
        mul  $t0, $a1, $t8
        addu $t0, $t0, $a0
        sll  $t0, $t0, 2
        la   $t1, frame
        addu $t0, $t0, $t1            # first pixel
        sll  $t8, $t8, 2              # bytes per row
fb_row: move $t1, $t0
        move $t2, $a2
fb_px:  sw   $v1, 0($t1)
        addiu $t1, $t1, 4
        addiu $t2, $t2, -1
        bnez $t2, fb_px
        addu $t0, $t0, $t8
        addiu $a3, $a3, -1
        bnez $a3, fb_row
        jr   $ra

# ---------------------------------------------------------------------------
# infer: runs every layer on arenaA; leaves the two logits in logit0 / logit1.
infer:
        addiu $sp, $sp, -12
        sw   $ra, 0($sp)
        sw   $s0, 4($sp)
        sw   $s1, 8($sp)
        lw   $s0, model
        addiu $s0, $s0, 44            # first layer
        lw   $s1, nlayers
        lw   $t0, arenaA
        sw   $t0, c_in
        lw   $t0, arenaB
        sw   $t0, c_out
in_layer:
        la   $t1, L_type              # copy the 18-word layer header
        li   $t2, 18
in_copy:
        lw   $t3, 0($s0)
        sw   $t3, 0($t1)
        addiu $s0, $s0, 4
        addiu $t1, $t1, 4
        addiu $t2, $t2, -1
        bnez $t2, in_copy
        lw   $t0, L_type
        li   $t1, 3
        bne  $t0, $t1, in_conv
        jal  avgpool
        j    in_next
in_conv:
        lw   $t1, L_outC
        sll  $t1, $t1, 2
        sw   $s0, c_bias
        addu $s0, $s0, $t1
        sw   $s0, c_mult
        addu $s0, $s0, $t1
        sw   $s0, c_shift
        addu $s0, $s0, $t1
        sw   $s0, c_w
        lw   $t2, L_kH
        lw   $t3, L_kW
        mul  $t2, $t2, $t3            # kH * kW
        li   $t1, 1
        bne  $t0, $t1, in_dw
        lw   $t3, L_inC
        mul  $t2, $t2, $t3
        sw   $t2, c_wstride           # weights per output channel
        lw   $t3, L_outC
        mul  $t2, $t2, $t3
        addiu $t2, $t2, 3
        li   $t3, -4
        and  $t2, $t2, $t3
        addu $s0, $s0, $t2
        jal  conv
        j    in_next
in_dw:  lw   $t3, L_outC
        mul  $t2, $t2, $t3
        addiu $t2, $t2, 3
        li   $t3, -4
        and  $t2, $t2, $t3
        addu $s0, $s0, $t2
        jal  dwconv
in_next:
        lw   $t0, c_in                # the output feeds the next layer
        lw   $t1, c_out
        sw   $t1, c_in
        sw   $t0, c_out
        addiu $s1, $s1, -1
        bnez $s1, in_layer
        lw   $t0, c_in
        lb   $t1, 0($t0)
        sw   $t1, logit0
        lb   $t1, 1($t0)
        sw   $t1, logit1
        lw   $ra, 0($sp)
        lw   $s0, 4($sp)
        lw   $s1, 8($sp)
        addiu $sp, $sp, 12
        jr   $ra

# Saves / restores $ra and $s0-$s7 for the kernels.
        .macro PUSH
        addiu $sp, $sp, -36
        sw   $ra, 0($sp)
        sw   $s0, 4($sp)
        sw   $s1, 8($sp)
        sw   $s2, 12($sp)
        sw   $s3, 16($sp)
        sw   $s4, 20($sp)
        sw   $s5, 24($sp)
        sw   $s6, 28($sp)
        sw   $s7, 32($sp)
        .end_macro
        .macro POP
        lw   $ra, 0($sp)
        lw   $s0, 4($sp)
        lw   $s1, 8($sp)
        lw   $s2, 12($sp)
        lw   $s3, 16($sp)
        lw   $s4, 20($sp)
        lw   $s5, 24($sp)
        lw   $s6, 28($sp)
        lw   $s7, 32($sp)
        addiu $sp, $sp, 36
        .end_macro

# requant: $v0 = clamp(mbqm($s3, mult[$s2], shift[$s2]) + outOff), stored at ($s6)+.
        .macro REQUANT
        move $a0, $s3
        sll  $t1, $s2, 2
        lw   $t0, c_mult
        addu $t0, $t0, $t1
        lw   $a1, 0($t0)
        lw   $t0, c_shift
        addu $t0, $t0, $t1
        lw   $a2, 0($t0)
        jal  mbqm
        lw   $t0, L_outOff
        addu $v0, $v0, $t0
        lw   $t0, L_actMin
        bge  $v0, $t0, rq_lo
        move $v0, $t0
rq_lo: lw   $t0, L_actMax
        ble  $v0, $t0, rq_hi
        move $v0, $t0
rq_hi: sb   $v0, 0($s6)
        addiu $s6, $s6, 1
        .end_macro

# conv: out[oy][ox][oc] = requant(bias[oc] + sum over ky, kx, ic of
#       (in[iy][ix][ic] + inOff) * w[oc][ky][kx][ic]), padding skipped.
conv:
        PUSH
        lw   $s6, c_out
        li   $s0, 0                   # oy
cv_oy:  li   $s1, 0                   # ox
cv_ox:  lw   $s7, c_w                 # weights of output channel 0
        li   $s2, 0                   # oc
cv_oc:  lw   $t0, c_bias
        sll  $t1, $s2, 2
        addu $t0, $t0, $t1
        lw   $s3, 0($t0)              # acc = bias
        lw   $t8, L_inOff
        lw   $t9, L_inC
        li   $s4, 0                   # ky
cv_ky:  lw   $t0, L_sH
        mul  $t0, $s0, $t0
        lw   $t1, L_padT
        subu $t0, $t0, $t1
        addu $t6, $t0, $s4            # iy
        bltz $t6, cv_kyn
        lw   $t1, L_inH
        bge  $t6, $t1, cv_kyn
        li   $s5, 0                   # kx
cv_kx:  lw   $t0, L_sW
        mul  $t0, $s1, $t0
        lw   $t1, L_padL
        subu $t0, $t0, $t1
        addu $t0, $t0, $s5            # ix
        bltz $t0, cv_kxn
        lw   $t1, L_inW
        bge  $t0, $t1, cv_kxn
        mul  $t2, $t6, $t1
        addu $t2, $t2, $t0
        mul  $t2, $t2, $t9
        lw   $t1, c_in
        addu $t2, $t2, $t1            # input pointer
        lw   $t1, L_kW
        mul  $t3, $s4, $t1
        addu $t3, $t3, $s5
        mul  $t3, $t3, $t9
        addu $t3, $t3, $s7            # weight pointer
        move $t4, $t9
cv_ic:  lb   $t0, 0($t2)
        lb   $t1, 0($t3)
        addu $t0, $t0, $t8
        mul  $t0, $t0, $t1
        addu $s3, $s3, $t0
        addiu $t2, $t2, 1
        addiu $t3, $t3, 1
        addiu $t4, $t4, -1
        bnez $t4, cv_ic
cv_kxn: addiu $s5, $s5, 1
        lw   $t0, L_kW
        blt  $s5, $t0, cv_kx
cv_kyn: addiu $s4, $s4, 1
        lw   $t0, L_kH
        blt  $s4, $t0, cv_ky
        REQUANT
        lw   $t0, c_wstride
        addu $s7, $s7, $t0
        addiu $s2, $s2, 1
        lw   $t0, L_outC
        blt  $s2, $t0, cv_oc
        addiu $s1, $s1, 1
        lw   $t0, L_outW
        blt  $s1, $t0, cv_ox
        addiu $s0, $s0, 1
        lw   $t0, L_outH
        blt  $s0, $t0, cv_oy
        POP
        jr   $ra

# dwconv: out[oy][ox][oc] = requant(bias[oc] + sum over ky, kx of
#         (in[iy][ix][oc / dm] + inOff) * w[ky][kx][oc]).
dwconv:
        PUSH
        lw   $s6, c_out
        li   $s0, 0                   # oy
dw_oy:  li   $s1, 0                   # ox
dw_ox:  li   $s2, 0                   # oc
dw_oc:  lw   $t0, c_bias
        sll  $t1, $s2, 2
        addu $t0, $t0, $t1
        lw   $s3, 0($t0)
        lw   $t0, L_dm
        divu $s2, $t0
        mflo $s7                      # input channel
        li   $s4, 0                   # ky
dw_ky:  lw   $t0, L_sH
        mul  $t0, $s0, $t0
        lw   $t1, L_padT
        subu $t0, $t0, $t1
        addu $t6, $t0, $s4            # iy
        bltz $t6, dw_kyn
        lw   $t1, L_inH
        bge  $t6, $t1, dw_kyn
        li   $s5, 0                   # kx
dw_kx:  lw   $t0, L_sW
        mul  $t0, $s1, $t0
        lw   $t1, L_padL
        subu $t0, $t0, $t1
        addu $t0, $t0, $s5            # ix
        bltz $t0, dw_kxn
        lw   $t1, L_inW
        bge  $t0, $t1, dw_kxn
        mul  $t2, $t6, $t1
        addu $t2, $t2, $t0
        lw   $t1, L_inC
        mul  $t2, $t2, $t1
        addu $t2, $t2, $s7
        lw   $t1, c_in
        addu $t2, $t2, $t1
        lb   $t2, 0($t2)              # input value
        lw   $t1, L_inOff
        addu $t2, $t2, $t1
        lw   $t1, L_kW
        mul  $t3, $s4, $t1
        addu $t3, $t3, $s5
        lw   $t1, L_outC
        mul  $t3, $t3, $t1
        addu $t3, $t3, $s2
        lw   $t1, c_w
        addu $t3, $t3, $t1
        lb   $t3, 0($t3)              # weight
        mul  $t2, $t2, $t3
        addu $s3, $s3, $t2
dw_kxn: addiu $s5, $s5, 1
        lw   $t0, L_kW
        blt  $s5, $t0, dw_kx
dw_kyn: addiu $s4, $s4, 1
        lw   $t0, L_kH
        blt  $s4, $t0, dw_ky
        REQUANT
        addiu $s2, $s2, 1
        lw   $t0, L_outC
        blt  $s2, $t0, dw_oc
        addiu $s1, $s1, 1
        lw   $t0, L_outW
        blt  $s1, $t0, dw_ox
        addiu $s0, $s0, 1
        lw   $t0, L_outH
        blt  $s0, $t0, dw_oy
        POP
        jr   $ra

# avgpool: out[oy][ox][c] = rounded mean of the window (inside the input), clamped.
avgpool:
        PUSH
        lw   $s6, c_out
        li   $s0, 0                   # oy
ap_oy:  li   $s1, 0                   # ox
ap_ox:  li   $s2, 0                   # c
ap_c:   li   $s3, 0                   # sum
        li   $s7, 0                   # count
        li   $s4, 0                   # ky
ap_ky:  lw   $t0, L_sH
        mul  $t0, $s0, $t0
        lw   $t1, L_padT
        subu $t0, $t0, $t1
        addu $t6, $t0, $s4            # iy
        bltz $t6, ap_kyn
        lw   $t1, L_inH
        bge  $t6, $t1, ap_kyn
        li   $s5, 0                   # kx
ap_kx:  lw   $t0, L_sW
        mul  $t0, $s1, $t0
        lw   $t1, L_padL
        subu $t0, $t0, $t1
        addu $t0, $t0, $s5            # ix
        bltz $t0, ap_kxn
        lw   $t1, L_inW
        bge  $t0, $t1, ap_kxn
        mul  $t2, $t6, $t1
        addu $t2, $t2, $t0
        lw   $t1, L_inC
        mul  $t2, $t2, $t1
        addu $t2, $t2, $s2
        lw   $t1, c_in
        addu $t2, $t2, $t1
        lb   $t2, 0($t2)
        addu $s3, $s3, $t2
        addiu $s7, $s7, 1
ap_kxn: addiu $s5, $s5, 1
        lw   $t0, L_kW
        blt  $s5, $t0, ap_kx
ap_kyn: addiu $s4, $s4, 1
        lw   $t0, L_kH
        blt  $s4, $t0, ap_ky
        srl  $t0, $s7, 1              # count / 2
        blez $s3, ap_neg
        addu $t1, $s3, $t0
        j    ap_div
ap_neg: subu $t1, $s3, $t0
ap_div: div  $t1, $s7                 # truncates toward zero, as in C
        mflo $v0
        lw   $t0, L_actMin
        bge  $v0, $t0, ap_lo
        move $v0, $t0
ap_lo:  lw   $t0, L_actMax
        ble  $v0, $t0, ap_hi
        move $v0, $t0
ap_hi:  sb   $v0, 0($s6)
        addiu $s6, $s6, 1
        addiu $s2, $s2, 1
        lw   $t0, L_outC
        blt  $s2, $t0, ap_c
        addiu $s1, $s1, 1
        lw   $t0, L_outW
        blt  $s1, $t0, ap_ox
        addiu $s0, $s0, 1
        lw   $t0, L_outH
        blt  $s0, $t0, ap_oy
        POP
        jr   $ra

# mbqm: TensorFlow Lite's MultiplyByQuantizedMultiplier.
#   $v0 = RoundingDivideByPOT(SaturatingRoundingDoublingHighMul($a0 << left, $a1), right)
#   with left = max(shift, 0), right = max(-shift, 0), shift = $a2.
# The doubling high multiply rounds half away from zero: for both signs that is
# floor((a * b + 2^30) / 2^31). Uses $t3-$t5 only.
mbqm:
        li   $t3, 0                   # right shift
        blez $a2, mq_right
        sllv $a0, $a0, $a2
        j    mq_mul
mq_right:
        subu $t3, $zero, $a2
mq_mul: mult $a0, $a1
        mfhi $t4
        mflo $t5
        lui  $v0, 0x4000
        addu $v0, $t5, $v0            # low word + 2^30
        sltu $t5, $v0, $t5            # carry
        addu $t4, $t4, $t5
        srl  $v0, $v0, 31
        sll  $t4, $t4, 1
        or   $v0, $v0, $t4            # (hi:lo) >> 31
        beqz $t3, mq_done
        li   $t4, 1                   # mask = (1 << right) - 1
        sllv $t4, $t4, $t3
        addiu $t4, $t4, -1
        and  $t5, $v0, $t4            # remainder
        srl  $t4, $t4, 1              # threshold = mask / 2 (+1 if negative)
        slt  $a0, $v0, $zero
        addu $t4, $t4, $a0
        srav $v0, $v0, $t3
        slt  $t4, $t4, $t5            # remainder > threshold: round up
        addu $v0, $v0, $t4
mq_done:
        jr   $ra
