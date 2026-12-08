# Data directives, addressing modes, byte order, unaligned access.
        .data
bytes:  .byte 1, -2, 0x7f, 'A'
halfs:  .half 1000, -1000
words:  .word 10, 20, 30, 40, -50
arr:    .word 0:4
ptr:    .word words, words+8
str:    .asciiz "abc"
        .align 2
buf:    .space 16
        .text
main:   la   $t0, bytes
        lb   $a0, 1($t0)
        jal  show                # -2
        lbu  $a0, 1($t0)
        jal  show                # 254
        lb   $a0, 3($t0)
        jal  show                # 65
        la   $t0, halfs
        lh   $a0, 2($t0)
        jal  show                # -1000
        lhu  $a0, 2($t0)
        jal  show                # 64536
        la   $t0, words
        li   $t1, 0
        li   $t2, 0
sum:    sll  $t3, $t1, 2
        add  $t3, $t3, $t0
        lw   $t4, 0($t3)
        add  $t2, $t2, $t4
        addi $t1, $t1, 1
        blt  $t1, 5, sum
        move $a0, $t2
        jal  show                # 50
        lw   $a0, words+12
        jal  show                # 40
        lw   $t5, ptr+4
        lw   $a0, 0($t5)
        jal  show                # 30
        li   $t6, 4
        lw   $a0, words($t6)
        jal  show                # 20
        la   $t0, arr
        li   $t1, 0x12345678
        sw   $t1, 4($t0)
        lb   $a0, 4($t0)
        jal  show                # 120
        lbu  $a0, 7($t0)
        jal  show                # 18
        sh   $t1, 8($t0)
        lhu  $a0, 8($t0)
        jal  show                # 22136
        sb   $t1, 12($t0)
        lw   $a0, 12($t0)
        jal  show                # 120
        la   $t0, buf
        li   $t1, 0x11223344
        sw   $t1, 0($t0)
        li   $t1, 0x55667788
        sw   $t1, 4($t0)
        ulw  $a0, 1($t0)
        jal  showx               # 0x88112233
        li   $t1, 0xAABBCCDD
        usw  $t1, 9($t0)
        lw   $a0, 8($t0)
        jal  showx               # 0xbbccdd00
        lw   $a0, 12($t0)
        jal  showx               # 0x000000aa
        la   $a0, str
        li   $v0, 4
        syscall
        li   $v0, 10
        syscall

show:   li   $v0, 1
        syscall
        li   $v0, 11
        li   $a0, 10
        syscall
        jr   $ra
showx:  li   $v0, 34
        syscall
        li   $v0, 11
        li   $a0, 10
        syscall
        jr   $ra
