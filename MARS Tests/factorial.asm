# Recursive factorial: asks for n (0 to 12) and prints n!
# Tests: keyboard input, recursion, the stack, mult/mflo.

        .data
prompt: .asciiz "Enter n (0-12): "
result: .asciiz "n! = "
bad:    .asciiz "Out of range, try again.\n"

        .text
        .globl  main
main:
        li      $v0, 4
        la      $a0, prompt
        syscall

        li      $v0, 5                  # read integer
        syscall
        move    $s0, $v0

        bltz    $s0, invalid
        bgt     $s0, 12, invalid        # 13! overflows 32 bits

        move    $a0, $s0
        jal     factorial
        move    $s1, $v0

        li      $v0, 4
        la      $a0, result
        syscall
        li      $v0, 1
        move    $a0, $s1
        syscall
        li      $v0, 11
        li      $a0, '\n'
        syscall

        li      $v0, 10
        syscall

invalid:
        li      $v0, 4
        la      $a0, bad
        syscall
        j       main

# factorial($a0) -> $v0
factorial:
        addi    $sp, $sp, -8
        sw      $ra, 4($sp)
        sw      $a0, 0($sp)

        bgt     $a0, 1, recurse
        li      $v0, 1                  # base case: 0! = 1! = 1
        addi    $sp, $sp, 8
        jr      $ra

recurse:
        addi    $a0, $a0, -1
        jal     factorial
        lw      $a0, 0($sp)
        lw      $ra, 4($sp)
        addi    $sp, $sp, 8
        mult    $v0, $a0
        mflo    $v0
        jr      $ra
