#!/usr/bin/env bash
# Differentially test PyToCp-Piler against real CPython, comparing stdout,
# stderr, and exit status for each supported .py fixture.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
if [ -z "${CXX:-}" ]; then
    CXX="$(command -v g++ || command -v clang++ || true)"
fi
if [ -z "$CXX" ]; then
    echo "ERROR: no GCC/Clang C++ compiler found; set CXX to a C++23 compiler." >&2
    exit 2
fi
if [ ! -x "$PILER" ]; then
    echo "ERROR: $PILER is missing; run 'make native' first." >&2
    exit 2
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
pass=0
fail=0

for py in "$ROOT"/examples/*.py; do
    [ -e "$py" ] || continue
    name="$(basename "$py" .py)"
    echo "=== $name ==="

    # Put the temporary reference file beside the temporary outputs, while
    # exposing examples/ on PYTHONPATH so sibling-module imports resolve.
    { echo "import sys"; cat "$py"; } > "$WORK/$name.ref.py"
    PYTHONPATH="$ROOT/examples${PYTHONPATH:+:$PYTHONPATH}" \
        python3 "$WORK/$name.ref.py" > "$WORK/$name.ref.out" 2> "$WORK/$name.ref.err"
    ref_status=$?

    if ! "$PILER" transpile "$py" -o "$WORK/$name.cpp" > "$WORK/$name.transpile.log" 2>&1; then
        echo "  FAIL: transpile error"
        cat "$WORK/$name.transpile.log"
        fail=$((fail+1))
        continue
    fi
    if ! "$CXX" -std=c++23 -O2 -Wall -Wextra -I"$ROOT/runtime" \
            "$WORK/$name.cpp" -o "$WORK/$name.bin" 2> "$WORK/$name.cc.log"; then
        echo "  FAIL: C++ compile error using $CXX"
        cat "$WORK/$name.cc.log"
        fail=$((fail+1))
        continue
    fi
    "$WORK/$name.bin" > "$WORK/$name.out" 2> "$WORK/$name.err"
    actual_status=$?

    ok=1
    if [ "$ref_status" -ne "$actual_status" ]; then
        echo "  FAIL: exit status differs (CPython $ref_status, PyToCp-Piler $actual_status)"
        ok=0
    fi
    if ! diff -u "$WORK/$name.ref.out" "$WORK/$name.out" > "$WORK/$name.stdout.diff"; then
        echo "  FAIL: stdout differs from real Python"
        cat "$WORK/$name.stdout.diff"
        ok=0
    fi
    if ! diff -u "$WORK/$name.ref.err" "$WORK/$name.err" > "$WORK/$name.stderr.diff"; then
        echo "  FAIL: stderr differs from real Python"
        cat "$WORK/$name.stderr.diff"
        ok=0
    fi

    if [ "$ok" -eq 1 ]; then
        echo "  PASS (matches CPython $(python3 --version 2>&1 | awk '{print $2}') exactly)"
        pass=$((pass+1))
    else
        fail=$((fail+1))
    fi
done

echo ""
echo "===================="
echo "Passed: $pass  Failed: $fail"
echo "===================="
[ "$fail" -eq 0 ]
