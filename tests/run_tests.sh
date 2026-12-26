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
DL_LIBS=()
if [[ "$(uname -s)" == Linux* ]]; then DL_LIBS=(-ldl); fi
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
    # CPython emits a compile-time SyntaxWarning for break/continue inside
    # finally on recent versions. This fixture targets runtime control-flow
    # semantics; suppress only that warning for this one differential while
    # keeping stdout, other stderr, and exit status comparisons intact.
    if [[ "$name" == loop_control_finally || "$name" == generator_return_value ]]; then
        CPYTHON_ARGS+=(-W ignore::SyntaxWarning)
    fi
    # Put the temporary reference file beside the temporary outputs, while
    # exposing examples/ on PYTHONPATH so sibling-module imports resolve.
    # PEP 263 encoding-cookie fixtures must remain the first/second physical
    # source line (and a UTF-8 BOM must remain at byte zero), so don't prepend
    # the usual `import sys` to those source files.
    if [[ "$name" == python315_source_encoding_* ]]; then
        cp "$py" "$WORK/$name.ref.py"
    else
        { echo "import sys"; cat "$py"; } > "$WORK/$name.ref.py"
    fi
    PYTHONPATH="$ROOT/examples${PYTHONPATH:+:$PYTHONPATH}" \
        "$PYTHON" "${CPYTHON_ARGS[@]}" "$WORK/$name.ref.py" > "$WORK/$name.ref.out" 2> "$WORK/$name.ref.err"
    ref_status=$?

    # The project targets CPython 3.15 semantics. CPython 3.15 changed a few
    # exception strings; when 3.13/3.14 is used as the reference interpreter,
    # normalize only those known reference lines to the target-version text.
    # This preserves useful older-interpreter regression runs without making
    # production runtime messages depend on the test machine's Python version.
    ref_normalized=0
    if (( PY_MAJOR == 3 && PY_MINOR < 15 )); then
        case "$name" in
            bytes_test|dunder_hash_auto_unhash|live_iterator_semantics) ref_normalized=1 ;;
        esac
        "$PYTHON" - "$name" "$WORK/$name.ref.out" <<'PY_NORMALIZE'
import pathlib, sys
name, path = sys.argv[1], pathlib.Path(sys.argv[2])
replacements = {
    "bytes_test": [
        ("slice indices must be integers or None or have an __index__ method",
         "slice indices must be integers or have an __index__ method"),
    ],
    "dunder_hash_auto_unhash": [
        ("dict key unhashable type: 'EqOnly'", "dict key cannot use 'EqOnly' as a dict key (unhashable type: 'EqOnly')"),
        ("set item unhashable type: 'EqOnly'", "set item cannot use 'EqOnly' as a set element (unhashable type: 'EqOnly')"),
        ("nested dict key unhashable type: 'list'", "nested dict key cannot use 'tuple' as a dict key (unhashable type: 'list')"),
        ("nested set item unhashable type: 'list'", "nested set item cannot use 'tuple' as a set element (unhashable type: 'list')"),
        ("custom hash dict custom hash failure", "custom hash dict cannot use 'HashRaisesTypeError' as a dict key (custom hash failure)"),
        ("custom hash set custom hash failure", "custom hash set cannot use 'HashRaisesTypeError' as a set element (custom hash failure)"),
        ("empty dict membership unhashable type: 'list'", "empty dict membership cannot use 'list' as a dict key (unhashable type: 'list')"),
        ("empty set membership unhashable type: 'list'", "empty set membership cannot use 'list' as a set element (unhashable type: 'list')"),
    ],
    "live_iterator_semantics": [
        ("set bad element unhashable type: 'list' 2", "set bad element cannot use 'list' as a set element (unhashable type: 'list') 2"),
        ("dict bad key unhashable type: 'list' 2", "dict bad key cannot use 'list' as a dict key (unhashable type: 'list') 2"),
        ("iter() returned non-iterator of type 'int'", "InvalidIterator.__iter__() must return an iterator, not int"),
    ],
}
text = path.read_text()
for old, new in replacements.get(name, []):
    text = text.replace(old, new)
path.write_text(text)
PY_NORMALIZE
    fi

    if ! "$PILER" transpile "$py" -o "$WORK/$name.cpp" > "$WORK/$name.transpile.log" 2>&1; then
        echo "  FAIL: transpile error"
        cat "$WORK/$name.transpile.log"
        fail=$((fail+1))
        continue
    fi
    if ! "$CXX" -std=c++23 -O2 -Wall -Wextra -I"$ROOT/runtime" \
            "$WORK/$name.cpp" "${DL_LIBS[@]}" -o "$WORK/$name.bin" 2> "$WORK/$name.cc.log"; then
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
        if [ "$ref_normalized" -eq 1 ]; then
            echo "  PASS (matches target CPython 3.15 wording; normalized CPython $PY_VERSION reference)"
        else
            echo "  PASS (matches CPython $PY_VERSION exactly)"
        fi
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
