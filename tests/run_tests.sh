#!/usr/bin/env bash
# Differentially test PyToCp-Piler against real CPython, comparing stdout,
# stderr, and exit status for each supported .py fixture. Optional positional
# arguments select fixture basenames (with or without `.py`) so long suites can
# be run in resumable, independently reported batches.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
PYTHON="${PYTHON:-python3}"
if ! command -v "$PYTHON" > /dev/null 2>&1; then
    echo "ERROR: CPython executable '$PYTHON' was not found; set PYTHON to the target interpreter." >&2
    exit 2
fi
PY_VERSION="$("$PYTHON" -c 'import sys; print("{}.{}.{}".format(*sys.version_info[:3]))' 2>/dev/null)" || {
    echo "ERROR: could not query the CPython version from '$PYTHON'." >&2
    exit 2
}
PY_MAJOR="${PY_VERSION%%.*}"
PY_MINOR="${PY_VERSION#*.}"
PY_MINOR="${PY_MINOR%%.*}"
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
skip=0

if [ "$#" -gt 0 ]; then
    test_files=()
    for requested in "$@"; do
        name="${requested%.py}"
        py="$ROOT/examples/$name.py"
        if [ ! -f "$py" ]; then
            echo "ERROR: unknown test fixture '$requested' (expected examples/$name.py)." >&2
            exit 2
        fi
        test_files+=("$py")
    done
else
    shopt -s nullglob
    test_files=("$ROOT"/examples/*.py)
fi

for py in "${test_files[@]}"; do
    name="$(basename "$py" .py)"
    echo "=== $name ==="
    if [[ "$name" == python315_* ]] && (( PY_MAJOR < 3 || (PY_MAJOR == 3 && PY_MINOR < 15) )); then
        echo "  SKIP: fixture requires CPython 3.15+ syntax (running $PY_VERSION)"
        skip=$((skip+1))
        continue
    fi

    # DeprecationWarning output is intentionally outside this runtime
    # differential: the transpiler does not implement CPython's warning
    # filters/stack locations. Python 3.15 now enables a few deprecations
    # exercised by legacy compatibility fixtures (`~bool`, complex(real,
    # complex)), so suppress only that category in the reference run; the
    # underlying values and exceptions remain compared byte-for-byte.
    CPYTHON_ARGS=()
    if (( PY_MAJOR > 3 || (PY_MAJOR == 3 && PY_MINOR >= 15) )); then
        CPYTHON_ARGS=(-W ignore::DeprecationWarning)
    fi
    # Put the temporary reference file beside the temporary outputs, while
    # exposing examples/ on PYTHONPATH so sibling-module imports resolve.
    { echo "import sys"; cat "$py"; } > "$WORK/$name.ref.py"
    PYTHONPATH="$ROOT/examples${PYTHONPATH:+:$PYTHONPATH}" \
        "$PYTHON" "${CPYTHON_ARGS[@]}" "$WORK/$name.ref.py" > "$WORK/$name.ref.out" 2> "$WORK/$name.ref.err"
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
        echo "  PASS (matches CPython $PY_VERSION exactly)"
        pass=$((pass+1))
    else
        fail=$((fail+1))
    fi
done

echo ""
echo "===================="
echo "Passed: $pass  Failed: $fail  Skipped: $skip"
echo "===================="
[ "$fail" -eq 0 ]
