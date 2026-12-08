# Coprocessor 1: single/double arithmetic, conversions, compares, Java-style printing.
        .data
f1:     .float 1.5
f2:     .float 2.25
two:    .float 2.0
half:   .float 2.5
mhalf:  .float -1.5
big:    .float 12345678.0
small:  .float 0.0001
tenth:  .float 0.1
third:  .float 0.33333334
e10:    .float 1e10
hund:   .float 100
milli:  .float 0.001
d1:     .double 3.0
d2:     .double 0.1
        .text
main:   l.s   $f0, f1
        l.s   $f1, f2
        add.s $f12, $f0, $f1
        jal   pf                 # 3.75
        mul.s $f12, $f0, $f1
        jal   pf                 # 3.375
        sub.s $f12, $f0, $f1
        jal   pf                 # -0.75
        div.s $f12, $f1, $f0
        jal   pf                 # 1.5
        l.s   $f12, big
        jal   pf                 # 1.2345678E7
        l.s   $f12, small
        jal   pf                 # 1.0E-4
        l.s   $f12, tenth
        jal   pf                 # 0.1
        l.s   $f12, third
        jal   pf                 # 0.33333334
        l.s   $f12, e10
        jal   pf                 # 1.0E10
        l.s   $f12, hund
        jal   pf                 # 100.0
        l.s   $f12, milli
        jal   pf                 # 0.001
        li    $t0, 7
        mtc1  $t0, $f2
        cvt.s.w $f12, $f2
        jal   pf                 # 7.0
        l.s   $f2, two
        sqrt.s $f12, $f2
        jal   pf                 # 1.4142135
        neg.s $f12, $f0
        jal   pf                 # -1.5
        abs.s $f12, $f12
        jal   pf                 # 1.5
        l.d   $f2, d1
        l.d   $f4, d2
        add.d $f12, $f2, $f4
        jal   pd                 # 3.1
        mul.d $f12, $f4, $f2
        jal   pd                 # 0.30000000000000004
        cvt.d.s $f12, $f0
        jal   pd                 # 1.5
        l.s   $f6, f2
        cvt.w.s $f6, $f6
        mfc1  $a0, $f6
        jal   pi                 # 2
        l.s   $f6, half
        round.w.s $f6, $f6
        mfc1  $a0, $f6
        jal   pi                 # 2
        l.s   $f6, mhalf
        floor.w.s $f8, $f6
        mfc1  $a0, $f8
        jal   pi                 # -2
        ceil.w.s $f8, $f6
        mfc1  $a0, $f8
        jal   pi                 # -1
        c.lt.s $f0, $f1
        bc1f  notlt
        li    $a0, 1
        jal   pi                 # 1
notlt:  c.eq.s 1, $f0, $f1
        bc1t  1, iseq
        li    $a0, 0
        jal   pi                 # 0
iseq:   c.le.d $f4, $f2
        li    $t1, 5
        li    $t2, 9
        movt  $t1, $t2           # cc 0 is true -> $t1 = 9
        move  $a0, $t1
        jal   pi                 # 9
        li    $v0, 10
        syscall

pf:     li    $v0, 2
        syscall
        j     nl
pd:     li    $v0, 3
        syscall
        j     nl
pi:     li    $v0, 1
        syscall
nl:     li    $v0, 11
        li    $a0, 10
        syscall
        jr    $ra
