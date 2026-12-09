#!/bin/bash
# Checks that fused lw/lb/madd steps, runs of them executed as one native dot
# product, and matched matrix-multiply loops executed natively behave exactly like
# the separate instructions: runs each tests/fuse/*.asm
# with and without fusion, stopping after every instruction count up to the end,
# with and without delayed branching, and compares the output, the error, the
# instruction count and the registers (including HI, LO, pc and the FPU).
cd "$(dirname "$0")/../.." || exit 1
BIN=${BIN:-./build/titan}  # BIN=... to check another build
REGS=()
for r in t0 t1 t2 t3 t4 t5 t6 t7 t8 t9 s0 s1 s2 s3 s4 s5 s6 s7 hi lo pc; do REGS+=("\$$r"); done
for i in $(seq 0 31); do REGS+=("\$f$i"); done
fail=0
runs=0
for P in tests/fuse/*.asm; do
  # options ($db, the step limit, nofuse) as separate words; register names literally
  run() { "$BIN" nc ic "$@" "$P" "${REGS[@]}" 2>&1; }
  total=$(run | grep -E '^[0-9]+$' | tail -1)
  for n in $(seq 1 $((total + 2))) ""; do
    for db in "" db; do
      lim=$n
      # with delayed branching the programs' loops need not end: always cap those runs
      [ -n "$db" ] && [ -z "$n" ] && lim=200000
      a=$(run $db $lim)
      b=$(run $db $lim nofuse)
      runs=$((runs + 1))
      if [ "$a" != "$b" ]; then
        echo "DIFF in $P at limit '$n' $db"
        diff <(echo "$b") <(echo "$a") | head -10
        fail=$((fail + 1))
      fi
    done
  done
done
echo "fused vs unfused: $((runs - fail)) of $runs runs identical"
[ "$fail" -eq 0 ]
