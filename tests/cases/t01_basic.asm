# Basic syscalls, loops and immediates.
        .data
msg:    .asciiz "Hello, MIPS!\n"
        .text
main:   li   $v0, 4
        la   $a0, msg
        syscall
        li   $t0, 0              # sum 1..10
        li   $t1, 1
loop:   add  $t0, $t0, $t1
        addi $t1, $t1, 1
        ble  $t1, 10, loop
        move $a0, $t0
        li   $v0, 1
        syscall
        li   $v0, 11
        li   $a0, '\n'
        syscall
        li   $a0, -42
        li   $v0, 1
        syscall
        li   $a0, 10
        li   $v0, 11
        syscall
        li   $a0, 0xFFFFFFFF
        li   $v0, 36             # print unsigned
        syscall
        li   $v0, 11
        li   $a0, 10
        syscall
        li   $a0, 255
        li   $v0, 34             # print hex
        syscall
        li   $v0, 11
        li   $a0, 10
        syscall
        li   $a0, 5
        li   $v0, 35             # print binary
        syscall
        li   $v0, 10
        syscall
