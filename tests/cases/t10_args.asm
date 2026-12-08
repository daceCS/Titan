# Program arguments (pa): $a0 = argc, $a1 = argv.
        .text
main:   move $s0, $a0
        move $s1, $a1
        li   $v0, 1
        syscall
        li   $s2, 0
next:   beq  $s2, $s0, end
        li   $v0, 11
        li   $a0, ' '
        syscall
        sll  $t0, $s2, 2
        add  $t0, $t0, $s1
        lw   $a0, 0($t0)
        li   $v0, 4
        syscall
        addi $s2, $s2, 1
        j    next
end:    li   $v0, 10
        syscall
