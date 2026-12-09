# RISC-V RV32IM, no hardware limits: sum 1..10 and print it.   target: rv32
# For the ESP32-C3, use   target: esp32c3
# Services (ecall): number in a7, argument in a0:
#   1 print int, 4 print string, 5 read int, 10 exit, 11 print char, 17 exit(code)
.text
main:
    li   t0, 0
    li   t1, 1
    li   t2, 10
loop:
    add  t0, t0, t1
    addi t1, t1, 1
    ble  t1, t2, loop
    la   a0, msg
    li   a7, 4
    ecall
    mv   a0, t0
    li   a7, 1
    ecall
    li   a0, 10
    li   a7, 11
    ecall
    li   a7, 10
    ecall
.data
msg: .asciz "Sum 1..10 = "
