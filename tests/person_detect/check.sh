#!/bin/bash
# examples/person_detect.asm against TensorFlow Lite: the logits TFLite's reference
# kernels give for TFLite Micro's two test pictures (96 x 96 grayscale, Apache 2.0).
cd "$(dirname "$0")/../../examples" || exit 1
fail=0
check() {
  got="$(../build/titan nc person_detect.asm pa "../tests/person_detect/$1.raw" 2>&1 | grep '^logits:')"
  if [ "$got" == "logits: $2" ]; then echo "PASS person_detect $1 ($got)"; else echo "FAIL person_detect $1: want 'logits: $2', got '$got'"; fail=1; fi
}
check person "-112 110"
check no_person "38 -39"
exit $fail
