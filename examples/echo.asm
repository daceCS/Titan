# echo.asm: Keyboard and Display MMIO Simulator demo. Characters typed in the
# tool's keyboard area come back in upper case on its display.
# Tools > Keyboard and Display MMIO Simulator, then Run. Runs until stopped.
        .text
main:   li   $s0, 0xffff0000
wait:   lw   $t0, 0($s0)        # receiver control: bit 0 = a key is ready
        andi $t0, $t0, 1
        beqz $t0, wait
        lw   $t1, 4($s0)        # receiver data: the key
        blt  $t1, 'a', out
        bgt  $t1, 'z', out
        addiu $t1, $t1, -32     # to upper case
out:    lw   $t0, 8($s0)        # transmitter control: bit 0 = ready
        andi $t0, $t0, 1
        beqz $t0, out
        sw   $t1, 12($s0)       # transmitter data: show it
        j    wait
