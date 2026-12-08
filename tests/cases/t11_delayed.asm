# Delayed branching (db option): the instruction after a jump executes.
        .text
main:   li   $t0, 1
        j    skip
        li   $t0, 2
        li   $t0, 3
skip:   move $a0, $t0
        li   $v0, 1
        syscall
        li   $v0, 10
        syscall
        nop
