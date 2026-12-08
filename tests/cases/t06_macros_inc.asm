# Included by t06_macros.asm
.macro print_int (%x)
        li   $v0, 1
        add  $a0, $zero, %x
        syscall
.end_macro
.macro print_char(%c)
        li   $v0, 11
        li   $a0, %c
        syscall
.end_macro
.macro newline
        print_char('\n')
.end_macro
.macro max(%dst, %a, %b)
        li   %dst, %a
        li   $t9, %b
        bge  %dst, $t9, skip
        move %dst, $t9
skip:
.end_macro
.macro done
        li   $v0, 10
        syscall
.end_macro
