# .include, .eqv and .macro (with parameters and macro-local labels).
.include "t06_macros_inc.asm"
.eqv COUNT 5
.eqv SPACE ' '
        .text
main:   li   $t0, 0
loop:   print_int($t0)
        print_char(SPACE)
        addi $t0, $t0, 1
        blt  $t0, COUNT, loop
        newline
        max($t1, 3, 9)
        print_int($t1)
        newline
        max($t1, 12, 4)
        print_int($t1)
        newline
        done
