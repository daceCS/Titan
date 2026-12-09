# Sieve of Eratosthenes over 2,000,000 bytes, repeated 5 times (byte loads and stores)
	.data
flags:	.space 2000000
	.text
main:	li $s7, 5
rep:	la $s0, flags
	li $s1, 2000000
	# clear
	move $t0, $zero
clr:	addu $t1, $s0, $t0
	sb $zero, 0($t1)
	addiu $t0, $t0, 1
	bne $t0, $s1, clr
	li $t0, 2
	li $s2, 0
outer:	mul $t2, $t0, $t0
	bge $t2, $s1, count
	addu $t1, $s0, $t0
	lb $t3, 0($t1)
	bnez $t3, next
inner:	addu $t1, $s0, $t2
	li $t4, 1
	sb $t4, 0($t1)
	addu $t2, $t2, $t0
	blt $t2, $s1, inner
next:	addiu $t0, $t0, 1
	j outer
count:	li $t0, 2
cnt:	addu $t1, $s0, $t0
	lb $t3, 0($t1)
	bnez $t3, skip
	addiu $s2, $s2, 1
skip:	addiu $t0, $t0, 1
	bne $t0, $s1, cnt
	addiu $s7, $s7, -1
	bnez $s7, rep
	move $a0, $s2
	li $v0, 1
	syscall
	li $v0, 10
	syscall
