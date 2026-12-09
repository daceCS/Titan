# target: rv32
# mul/div/rem, shifts, li with a large value, la, loads and stores, call/ret.
.data
buf:  .word 0, 0
vals: .word 100, -7
.text
main:
    la   s0, vals
    lw   t0, 0(s0)
    lw   t1, 4(s0)
    mul  a0, t0, t1          # -700
    call pr
    div  a0, t0, t1          # -14 (rounds toward zero)
    call pr
    rem  a0, t0, t1          # 2 (sign of the dividend)
    call pr
    li   a0, 0x12345678
    srli a0, a0, 8           # 0x123456 = 1193046
    call pr
    li   t2, -1
    srai a0, t2, 4           # -1
    call pr
    la   s1, buf
    li   t3, 12345
    sw   t3, 4(s1)
    lw   a0, 4(s1)           # 12345
    call pr
    sltu a0, t1, t0          # unsigned -7 is huge: 0
    call pr
    li   a0, 5
    li   a7, 17
    ecall
pr:
    li   a7, 1
    ecall
    li   a0, 10
    li   a7, 11
    ecall
    ret
