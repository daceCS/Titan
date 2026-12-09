#!/bin/bash
# Runs every tests/cases/*.asm and tests/targets/*.asm (other machines: ARM, x86, RISC-V) through the simulator and compares stdout
# (and the exit code) with the expected .out (and .code) files.
#   NAME.args  extra command-line arguments (e.g. "db" or "pa a b")
#   NAME.in    stdin for the program
#   NAME.code  expected exit code (default 0)
cd "$(dirname "$0")/.." || exit 1
BIN=./build/titan
pass=0
fail=0
skip=0
targets="$($BIN list-targets | cut -f1)"
for asm in tests/cases/*.asm tests/targets/*.asm; do
  name="${asm%.asm}"
  case "$name" in *_inc) continue ;; esac
  # Programs for other machines (target: id) need that target built in (Unicorn, Keystone, Capstone).
  want="$(head -12 "$asm" | grep -io 'target: *[a-z0-9_-]*' | head -1 | sed 's/.*: *//' | tr 'A-Z' 'a-z')"
  if [ -n "$want" ] && ! echo "$targets" | grep -qx "$want"; then
    skip=$((skip + 1))
    echo "SKIP $(basename "$name") (target $want is not built in)"
    continue
  fi
  args=""
  [ -f "$name.args" ] && args="$(cat "$name.args")"
  input=/dev/null
  [ -f "$name.in" ] && input="$name.in"
  want_code=0
  [ -f "$name.code" ] && want_code="$(cat "$name.code")"
  actual="$(eval "$BIN nc \"$asm\" $args" < "$input" 2>/tmp/mips_test_err; echo "rc=$?")"
  expected="$(cat "$name.out"; echo "rc=$want_code")"
  if [ "$actual" == "$expected" ]; then
    pass=$((pass + 1))
    echo "PASS $(basename "$name")"
  else
    fail=$((fail + 1))
    echo "FAIL $(basename "$name")"
    diff <(echo "$expected") <(echo "$actual") | head -20
    head -5 /tmp/mips_test_err
  fi
done
echo "$pass passed, $fail failed$([ "$skip" -gt 0 ] && echo ", $skip skipped")"
[ "$fail" -eq 0 ]
