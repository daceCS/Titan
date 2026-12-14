# Bubble sort: sorts an array in memory and prints it before and after.
# Tests: .data/.text, loads and stores, loops, branches, procedure calls.

        .data
array:  .word   42, -7, 19, 0, 88, 3, -25, 61, 5, 14
length: .word   10
before: .asciiz "Before: "
after:  .asciiz "After:  "

        .text
        .globl  main
main:
        li      $v0, 4
        la      $a0, before
        syscall
        jal     print_array

        jal     sort

        li      $v0, 4
        la      $a0, after
        syscall
        jal     print_array

        li      $v0, 10
        syscall

# Bubble sort, stopping early once a pass makes no swaps
sort:
        lw      $t0, length
        addi    $t0, $t0, -1            # comparisons in this pass
pass:
        blez    $t0, sort_done
        la      $t1, array
        li      $t2, 0                  # index
        li      $t3, 0                  # swapped flag
inner:
        bge     $t2, $t0, end_pass
        lw      $t4, 0($t1)
        lw      $t5, 4($t1)
        ble     $t4, $t5, no_swap
        sw      $t5, 0($t1)
        sw      $t4, 4($t1)
        li      $t3, 1
no_swap:
        addi    $t1, $t1, 4
        addi    $t2, $t2, 1
        j       inner
end_pass:
        beqz    $t3, sort_done
        addi    $t0, $t0, -1
        j       pass
sort_done:
        jr      $ra

# Print the array on one line, separated by spaces
print_array:
        la      $t0, array
        lw      $t1, length
print_loop:
        blez    $t1, print_done
        li      $v0, 1
        lw      $a0, 0($t0)
        syscall
        li      $v0, 11
        li      $a0, ' '
        syscall
        addi    $t0, $t0, 4
        addi    $t1, $t1, -1
        j       print_loop
print_done:
        li      $v0, 11
        li      $a0, '\n'
        syscall
        jr      $ra
