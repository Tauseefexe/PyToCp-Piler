#!/usr/bin/env bash
# Targeted CPython 3.15 grammar/compile-time checks for PEP 798 and PEP 810.
# The full differential runner covers execution; this script also checks
# PEP 810's context restrictions, which are compile-time SyntaxErrors rather
# than runtime behavior.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
PYTHON="${PYTHON:-python3}"

if ! command -v "$PYTHON" > /dev/null 2>&1; then
    echo "ERROR: CPython executable '$PYTHON' was not found; set PYTHON to the target interpreter." >&2
    exit 2
fi
PY_VERSION="$("$PYTHON" -c 'import sys; print("{}.{}.{}".format(*sys.version_info[:3]))')"
PY_MAJOR="${PY_VERSION%%.*}"
PY_MINOR="${PY_VERSION#*.}"
PY_MINOR="${PY_MINOR%%.*}"
if (( PY_MAJOR < 3 || (PY_MAJOR == 3 && PY_MINOR < 15) )); then
    echo "SKIP: PEP 798/810 checks require CPython 3.15+ (running $PY_VERSION)"
    exit 0
fi
if [ ! -x "$PILER" ]; then
    echo "ERROR: $PILER is missing; run 'make native' first." >&2
    exit 2
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

for fixture in python315_unpack_comprehensions.py python315_lazy_imports.py; do
    path="$ROOT/examples/$fixture"
    if ! "$PYTHON" - "$path" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION rejected valid 3.15 fixture $fixture" >&2
        exit 1
    fi
    if ! "$PILER" check "$path" > "$WORK/$fixture.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler rejected valid 3.15 fixture $fixture" >&2
        cat "$WORK/$fixture.piler.log" >&2
        exit 1
    fi
    echo "PASS: $fixture parses in CPython $PY_VERSION and PyToCp-Piler"
done

check_rejected() {
    local name="$1" expected="$2" source="$3"
    local file="$WORK/$name.py"
    printf '%b' "$source" > "$file"

    if "$PYTHON" - "$file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
    then
        echo "FAIL: CPython $PY_VERSION unexpectedly accepted $name" >&2
        exit 1
    fi
    if "$PILER" check "$file" > "$WORK/$name.piler.log" 2>&1; then
        echo "FAIL: PyToCp-Piler unexpectedly accepted $name" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    if ! grep -F "$expected" "$WORK/$name.piler.log" >/dev/null; then
        echo "FAIL: PyToCp-Piler rejected $name for an unexpected reason" >&2
        cat "$WORK/$name.piler.log" >&2
        exit 1
    fi
    echo "PASS: $name rejected by CPython $PY_VERSION and PyToCp-Piler"
}

check_rejected lazy_in_function \
    "lazy import not allowed inside functions" \
    $'def f():\n    lazy import builtins\n'
check_rejected lazy_in_class \
    "lazy import not allowed inside classes" \
    $'class C:\n    lazy import builtins\n'
check_rejected lazy_in_try \
    "lazy import not allowed inside try/except blocks" \
    $'try:\n    lazy import builtins\nexcept Exception:\n    pass\n'
check_rejected lazy_star_import \
    "lazy from ... import * is not allowed" \
    $'lazy from builtins import *\n'
check_rejected lazy_future_import \
    "lazy from __future__ import is not allowed" \
    $'lazy from __future__ import annotations\n'
check_rejected double_star_generator_expression \
    "cannot use dict unpacking in a generator expression" \
    $'sum(**mapping for mapping in mappings)\n'

# Relative imports are valid CPython syntax (including with PEP 810's lazy
# prefix), but this compiler's flat module model cannot resolve packages.
# Confirm the Piler reaches that explicit module-layout diagnostic rather
# than rejecting the valid form in its parser.
relative_file="$WORK/lazy_relative_import.py"
printf '%s\n' 'lazy from ..subpackage import name' > "$relative_file"
if ! "$PYTHON" - "$relative_file" >/dev/null 2>&1 <<'PY'
import pathlib, sys
compile(pathlib.Path(sys.argv[1]).read_text(), sys.argv[1], "exec")
PY
then
    echo "FAIL: CPython $PY_VERSION rejected a valid relative lazy import" >&2
    exit 1
fi
if "$PILER" check "$relative_file" > "$WORK/lazy_relative_import.piler.log" 2>&1; then
    echo "FAIL: PyToCp-Piler unexpectedly resolved an unsupported package import" >&2
    exit 1
fi
if ! grep -F "dotted/package imports are not supported" "$WORK/lazy_relative_import.piler.log" >/dev/null; then
    echo "FAIL: valid relative import did not pass parsing before the module-layout diagnostic" >&2
    cat "$WORK/lazy_relative_import.piler.log" >&2
    exit 1
fi
echo "PASS: relative lazy import parses; package resolution is rejected explicitly"

echo "CPython 3.15 grammar checks passed."
