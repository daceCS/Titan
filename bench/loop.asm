# Tight integer ALU loop
	.text
main:	li $t0, 0
	li $t1, 20000000
	li $t2, 0
loop:	addu $t2, $t2, $t0
	xor  $t3, $t2, $t0
	sll  $t3, $t3, 1
	addiu $t0, $t0, 1
	bne  $t0, $t1, loop
	move $a0, $t2
	li $v0, 1
	syscall
	li $v0, 10
	syscall
