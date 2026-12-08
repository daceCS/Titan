# hello.asm: reads a number n and prints the first n Fibonacci numbers.
        .data
ask:    .asciiz "How many Fibonacci numbers? "
sep:    .asciiz " "
nl:     .asciiz "\n"

        .text
main:   li   $v0, 4            # print the question
        la   $a0, ask
        syscall
        li   $v0, 5            # read an integer into $v0
        syscall
        move $t2, $v0          # $t2 = how many are left
        li   $t0, 0            # a
        li   $t1, 1            # b
loop:   blez $t2, done
        li   $v0, 1            # print a
        move $a0, $t0
        syscall
        li   $v0, 4
        la   $a0, sep
        syscall
        addu $t3, $t0, $t1     # a, b = b, a + b
        move $t0, $t1
        move $t1, $t3
        addi $t2, $t2, -1
        j    loop
done:   li   $v0, 4
        la   $a0, nl
        syscall
        li   $v0, 10           # exit
        syscall
