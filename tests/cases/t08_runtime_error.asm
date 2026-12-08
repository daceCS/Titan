# Unhandled exception terminates with an error (exit code 1).
        .data
msg:    .asciiz "before\n"
        .text
main:   li   $v0, 4
        la   $a0, msg
        syscall
        lw   $t0, 0($zero)
        li   $v0, 4
        syscall
