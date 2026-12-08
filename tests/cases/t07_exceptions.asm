# Kernel exception handler at 0x80000180 handles overflow and trap, then resumes.
        .data
after:  .asciiz "resumed after overflow\n"
after2: .asciiz "resumed after trap\n"
handled: .asciiz "exception code "
        .text
main:   li   $t0, 0x7fffffff
        addi $t1, $t0, 1
        li   $v0, 4
        la   $a0, after
        syscall
        teqi $zero, 0
        li   $v0, 4
        la   $a0, after2
        syscall
        li   $v0, 10
        syscall

        .ktext 0x80000180
        mfc0 $k0, $13
        srl  $k0, $k0, 2
        andi $k0, $k0, 31
        li   $v0, 4
        la   $a0, handled
        syscall
        move $a0, $k0
        li   $v0, 1
        syscall
        li   $v0, 11
        li   $a0, 10
        syscall
        mfc0 $k0, $14
        addi $k0, $k0, 4
        mtc0 $k0, $14
        eret
