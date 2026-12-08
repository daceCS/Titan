# Pseudo-instructions and integer ALU semantics.
        .text
main:   li   $a0, 100000
        jal  show
        li   $a0, -70000
        jal  show
        li   $t0, 7
        li   $t1, 3
        li   $t2, -7
        mul  $a0, $t0, $t1
        jal  show                # 21
        div  $a0, $t0, $t1
        jal  show                # 2
        rem  $a0, $t0, $t1
        jal  show                # 1
        div  $a0, $t2, $t1
        jal  show                # -2
        rem  $a0, $t2, $t1
        jal  show                # -1
        abs  $a0, $t2
        jal  show                # 7
        neg  $a0, $t0
        jal  show                # -7
        not  $a0, $t0
        jal  show                # -8
        seq  $a0, $t0, 7
        jal  show                # 1
        sne  $a0, $t0, $t1
        jal  show                # 1
        sge  $a0, $t1, $t0
        jal  show                # 0
        sgt  $a0, $t0, $t1
        jal  show                # 1
        sle  $a0, $t0, 7
        jal  show                # 1
        sgeu $a0, $t2, $t0
        jal  show                # 1
        li   $t3, 0x80000001
        rol  $a0, $t3, 1
        jal  show                # 3
        ror  $a0, $t3, 1
        jal  show                # -1073741824
        add  $a0, $t0, 100000
        jal  show                # 100007
        andi $a0, $t3, 0xFFFF
        jal  show                # 1
        and  $a0, $t3, 0x80000000
        jal  show                # -2147483648
        sub  $a0, $t0, 10
        jal  show                # -3
        sra  $a0, $t2, 1
        jal  show                # -4
        srl  $a0, $t2, 28
        jal  show                # 15
        sll  $a0, $t0, 4
        jal  show                # 112
        li   $t4, 5
        sllv $a0, $t0, $t4
        jal  show                # 224
        slt  $a0, $t2, $t0
        jal  show                # 1
        sltu $a0, $t2, $t0
        jal  show                # 0
        mult $t2, $t0
        mfhi $a0
        jal  show                # -1
        mflo $a0
        jal  show                # -49
        clz  $a0, $t0
        jal  show                # 29
        clo  $a0, $t2
        jal  show                # 29
        li   $a0, 0
        movn $a0, $t0, $t1
        jal  show                # 7
        li   $a0, 0
        movz $a0, $t0, $t1
        jal  show                # 0
        li   $s1, 0              # branch pseudo-ops
        blt  $t1, $t0, b1
        addi $s1, $s1, 1
b1:     bgt  $t1, $t0, b2
        addi $s1, $s1, 10
b2:     bge  $t0, 7, b3
        addi $s1, $s1, 100
b3:     bltu $t0, $t2, b4
        addi $s1, $s1, 1000
b4:     beqz $zero, b5
        addi $s1, $s1, 10000
b5:     bnez $zero, b6
        addi $s1, $s1, 100000
b6:     ble  $t0, $t1, b7
        addi $s1, $s1, 2
b7:     move $a0, $s1
        jal  show                # 100012
        li   $v0, 10
        syscall

show:   li   $v0, 1
        syscall
        li   $v0, 11
        li   $a0, 10
        syscall
        jr   $ra
