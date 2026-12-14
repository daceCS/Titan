# Prints every prime from 2 to 100 and how many there are.
# Tests: nested loops, division (div/mfhi), counting. No input needed.

        .data
header: .asciiz "Primes up to 100:\n"
total:  .asciiz "\nCount: "

        .text
        .globl  main
main:
        li      $v0, 4
        la      $a0, header
        syscall

        li      $s0, 2                  # candidate
        li      $s1, 0                  # primes found

next:
        bgt     $s0, 100, done
        li      $t0, 2                  # divisor
check:
        mul     $t1, $t0, $t0
        bgt     $t1, $s0, is_prime      # no divisor up to sqrt
        div     $s0, $t0
        mfhi    $t2                     # remainder
        beqz    $t2, advance            # divisible: not prime
        addi    $t0, $t0, 1
        j       check

is_prime:
        li      $v0, 1
        move    $a0, $s0
        syscall
        li      $v0, 11
        li      $a0, ' '
        syscall
        addi    $s1, $s1, 1

advance:
        addi    $s0, $s0, 1
        j       next

done:
        li      $v0, 4
        la      $a0, total
        syscall
        li      $v0, 1
        move    $a0, $s1
        syscall
        li      $v0, 11
        li      $a0, '\n'
        syscall

        li      $v0, 10
        syscall
