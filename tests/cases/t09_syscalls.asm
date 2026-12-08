# sbrk beyond MARS's 4 MB limit, file I/O, console input.
        .data
s_heap: .asciiz "heap ok "
s_wrote: .asciiz "\nwrote "
s_read: .asciiz "\nread "
s_colon: .asciiz ": "
s_int:  .asciiz "int "
s_flt:  .asciiz "\nfloat "
s_str:  .asciiz "\nstring "
fname:  .asciiz "build/t09_file.txt"
text:   .asciiz "hello file\n"
inbuf:  .space 64
rbuf:   .space 100
        .text
main:   li   $a0, 104857600      # 100 MiB
        li   $v0, 9
        syscall
        move $s0, $v0
        li   $t0, 104857596
        add  $t0, $t0, $s0
        li   $t1, 1234
        sw   $t1, 0($t0)
        lw   $s1, 0($t0)
        li   $v0, 4
        la   $a0, s_heap
        syscall
        move $a0, $s1
        li   $v0, 1
        syscall
        # write file
        li   $v0, 13
        la   $a0, fname
        li   $a1, 1
        li   $a2, 0
        syscall
        move $s2, $v0
        li   $v0, 15
        move $a0, $s2
        la   $a1, text
        li   $a2, 11
        syscall
        move $s3, $v0
        li   $v0, 16
        move $a0, $s2
        syscall
        li   $v0, 4
        la   $a0, s_wrote
        syscall
        move $a0, $s3
        li   $v0, 1
        syscall
        # read it back
        li   $v0, 13
        la   $a0, fname
        li   $a1, 0
        syscall
        move $s2, $v0
        li   $v0, 14
        move $a0, $s2
        la   $a1, rbuf
        li   $a2, 100
        syscall
        move $s3, $v0
        li   $v0, 16
        move $a0, $s2
        syscall
        li   $v0, 4
        la   $a0, s_read
        syscall
        move $a0, $s3
        li   $v0, 1
        syscall
        li   $v0, 4
        la   $a0, s_colon
        syscall
        la   $a0, rbuf
        syscall
        # console input
        li   $v0, 5
        syscall
        move $s4, $v0
        li   $v0, 4
        la   $a0, s_int
        syscall
        move $a0, $s4
        li   $v0, 1
        syscall
        li   $v0, 6
        syscall
        li   $v0, 4
        la   $a0, s_flt
        syscall
        mov.s $f12, $f0
        li   $v0, 2
        syscall
        li   $v0, 8
        la   $a0, inbuf
        li   $a1, 64
        syscall
        li   $v0, 4
        la   $a0, s_str
        syscall
        la   $a0, inbuf
        syscall
        li   $v0, 17
        li   $a0, 3
        syscall
