#!/usr/bin/env bash
# Differentially check sys.exit's OS status and stderr behavior across
# native-long boundaries without compiling a program for every test value.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
PYTHON="${PYTHON:-python3}"
CXX="${CXX:-$(command -v g++ || command -v clang++ || true)}"
if [ -z "$CXX" ]; then
    echo "ERROR: no GCC/Clang compiler found; set CXX." >&2
    exit 2
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cat > "$WORK/exit_case.py" <<'PY'
import sys

value = input()
if value == "none":
    sys.exit()
elif value == "explicit-none":
    sys.exit(None)
elif value == "true":
    sys.exit(True)
elif value == "false":
    sys.exit(False)
elif value == "text":
    sys.exit("exit message")
elif value == "float":
    sys.exit(3.5)
else:
    sys.exit(int(value))
PY

if ! "$PILER" transpile "$WORK/exit_case.py" -o "$WORK/exit_case.cpp" > "$WORK/transpile.log" 2>&1; then
    echo "FAIL: sys.exit boundary fixture did not transpile" >&2
    cat "$WORK/transpile.log" >&2
    exit 1
fi
if ! "$CXX" -std=c++23 -O2 -Wall -Wextra -I"$ROOT/runtime" \
        "$WORK/exit_case.cpp" -o "$WORK/exit_case.bin" 2> "$WORK/compile.log"; then
    echo "FAIL: sys.exit boundary fixture did not compile" >&2
    cat "$WORK/compile.log" >&2
    exit 1
fi

values=(
    none explicit-none true false text float
    0 1 255 256 257 -1 -255 -256 -257
    2147483648 4294967299 9223372036854775807 9223372036854775808
    1267650600228229401496703205376
    -9223372036854775808 -9223372036854775809
    -1267650600228229401496703205376
)
fail=0
for value in "${values[@]}"; do
    printf '%s\n' "$value" > "$WORK/input"
    "$PYTHON" "$WORK/exit_case.py" < "$WORK/input" > "$WORK/ref.out" 2> "$WORK/ref.err"
    ref_status=$?
    "$WORK/exit_case.bin" < "$WORK/input" > "$WORK/out" 2> "$WORK/err"
    actual_status=$?
    ok=1
    if [ "$ref_status" -ne "$actual_status" ]; then
        echo "FAIL: sys.exit($value) status differs (CPython $ref_status, PyToCp-Piler $actual_status)"
        ok=0
    fi
    if ! diff -u "$WORK/ref.out" "$WORK/out" >/dev/null; then
        echo "FAIL: sys.exit($value) stdout differs"
        diff -u "$WORK/ref.out" "$WORK/out"
        ok=0
    fi
    if ! diff -u "$WORK/ref.err" "$WORK/err" >/dev/null; then
        echo "FAIL: sys.exit($value) stderr differs"
        diff -u "$WORK/ref.err" "$WORK/err"
        ok=0
    fi
    if [ "$ok" -eq 1 ]; then
        echo "PASS: sys.exit($value) matches CPython (status $actual_status)"
    else
        fail=$((fail+1))
    fi
done

[ "$fail" -eq 0 ]
