@ target: arm
@ ldr rd, =label (literal pool), post-indexed loads, and a conditional loop.
.data
nums: .word 3, 1, 4, 1, 5, 9, 2, 6
msg:  .asciz "total="
.text
main:
    ldr  r2, =nums
    mov  r3, #8
    mov  r4, #0
sum:
    ldr  r1, [r2], #4
    add  r4, r4, r1
    subs r3, r3, #1
    bne  sum
    ldr  r0, =msg
    mov  r7, #4
    svc  #0
    mov  r0, r4
    mov  r7, #1
    svc  #0
    mov  r0, #10
    mov  r7, #11
    svc  #0
    mov  r7, #10
    svc  #0
