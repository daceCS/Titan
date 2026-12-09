# FPU: numeric integration of 4/(1+x^2) with 10,000,000 steps (double)
	.data
one:	.double 1.0
four:	.double 4.0
	.text
main:	li $t0, 10000000
	mtc1 $t0, $f0
	cvt.d.w $f0, $f0
	l.d $f2, one
	div.d $f4, $f2, $f0     # h
	l.d $f6, four
	mtc1 $zero, $f8
	mtc1 $zero, $f9         # sum
	mtc1 $zero, $f10
	mtc1 $zero, $f11        # x
	li $t1, 0
fl:	mul.d $f12, $f10, $f10
	add.d $f12, $f12, $f2
	div.d $f12, $f6, $f12
	add.d $f8, $f8, $f12
	add.d $f10, $f10, $f4
	addiu $t1, $t1, 1
	bne $t1, $t0, fl
	mul.d $f12, $f8, $f4
	li $v0, 3
	syscall
	li $v0, 10
	syscall
