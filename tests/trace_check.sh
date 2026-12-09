#!/bin/bash
# Runs build/trace_test (backstepping and tool tracer vs. plain execution) on
# every test program, with its arguments and input, with and without delayed
# branching.
cd "$(dirname "$0")/.." || exit 1
T=./build/trace_test
pass=0
fail=0
hello_in=$(mktemp)
printf '12\n' > "$hello_in"
trap 'rm -f "$hello_in"' EXIT
for asm in tests/cases/*.asm tests/fuse/*.asm examples/*.asm; do
  name="${asm%.asm}"
  case "$name" in *_inc) continue ;; esac
  args=""
  [ -f "$name.args" ] && args="$(cat "$name.args")"
  input=/dev/null
  [ -f "$name.in" ] && input="$name.in"
  [ "$asm" = examples/hello.asm ] && input="$hello_in"
  for db in "" db; do
    case " $args " in *" db "*) [ -n "$db" ] && continue ;; esac
    # program arguments ("pa ...") must stay last
    if out=$(eval "$T \"$asm\" $db sm $args" < "$input" 2>&1); then
      pass=$((pass + 1))
    else
      fail=$((fail + 1))
      echo "$out" | head -20
    fi
  done
done
echo "tracer and backstepping: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
