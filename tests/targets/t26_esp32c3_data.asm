# target: esp32c3
# Code in the instruction bus, data in DRAM: .equ, .byte, .align, .word, lbu loops, forward labels.
.equ COUNT, 3
.data
hello: .asciz "hi"
nums:  .byte 1, 2, 3
.align 2
w:     .word 0xdeadbeef
.text
main:
    la   t0, hello
again:
    lbu  a0, 0(t0)
    beqz a0, done
    li   a7, 11
    ecall
    addi t0, t0, 1
    j    again
done:
    li   t1, COUNT
    la   t2, nums
    li   t3, 0
sum:
    lbu  t4, 0(t2)
    add  t3, t3, t4
    addi t2, t2, 1
    addi t1, t1, -1
    bnez t1, sum
    mv   a0, t3              # 6
    li   a7, 1
    ecall
    la   t5, w
    lw   a0, 0(t5)           # 0xdeadbeef as a signed int
    li   a7, 1
    ecall
    li   a7, 10
    ecall
