#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PYTHON="${PYTHON:-python3}"
CXX="${CXX:-g++}"
TRIALS="${TRIALS:-5}"
PORTABLE_FLAGS="${PORTABLE_FLAGS:--O2 -flto}"
NATIVE_FLAGS="${NATIVE_FLAGS:--O3 -march=native -flto -funroll-loops}"

if ! [[ "$TRIALS" =~ ^[1-9][0-9]*$ ]]; then
    echo "TRIALS must be a positive integer." >&2
    exit 2
fi
if ! command -v "$PYTHON" >/dev/null 2>&1; then
    echo "Python oracle '$PYTHON' was not found; set PYTHON=/path/to/python." >&2
    exit 2
fi
if ! command -v "$CXX" >/dev/null 2>&1; then
    echo "C++ compiler '$CXX' was not found; set CXX=/path/to/g++ or clang++." >&2
    exit 2
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "Python 3 is required for portable wall-clock timing." >&2
    exit 2
fi

python_version="$($PYTHON -c 'import sys; print("{}.{}.{}".format(*sys.version_info[:3]))')"
compiler_version="$($CXX --version | sed -n '1p')"
printf 'Python oracle: %s (%s)\n' "$PYTHON" "$python_version"
printf 'C++ compiler: %s\n' "$compiler_version"
printf 'Trials per build: %s\n' "$TRIALS"

make -C "$ROOT" native CXX="$CXX"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
"$ROOT/build/pytocppiler" transpile "$ROOT/benchmark/bench.py" -o "$TMP/bench.generated.cpp"

read -r -a portable_flags <<< "$PORTABLE_FLAGS"
read -r -a native_flags <<< "$NATIVE_FLAGS"
"$CXX" -std=c++23 "${portable_flags[@]}" -I"$ROOT/runtime" \
    "$TMP/bench.generated.cpp" -o "$TMP/bench-portable"
"$CXX" -std=c++23 "${native_flags[@]}" -I"$ROOT/runtime" \
    "$TMP/bench.generated.cpp" -o "$TMP/bench-native"

"$PYTHON" "$ROOT/benchmark/bench.py" >"$TMP/reference.stdout" 2>"$TMP/reference.stderr"
: > "$TMP/results.tsv"

measure() {
    local label="$1"
    shift
    local trial
    for ((trial=1; trial<=TRIALS; trial++)); do
        python3 - "$TMP" "$@" <<'PY'
import pathlib
import subprocess
import sys
import time
root = pathlib.Path(sys.argv[1])
start = time.perf_counter()
result = subprocess.run(sys.argv[2:], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
elapsed = time.perf_counter() - start
(root / "actual.stdout").write_bytes(result.stdout)
(root / "actual.stderr").write_bytes(result.stderr)
(root / "elapsed").write_text(f"{elapsed:.6f}\n", encoding="ascii")
sys.exit(result.returncode)
PY
        if ! cmp -s "$TMP/reference.stdout" "$TMP/actual.stdout"; then
            echo "Output mismatch in $label trial $trial (stdout)." >&2
            diff -u "$TMP/reference.stdout" "$TMP/actual.stdout" >&2 || true
            return 1
        fi
        if ! cmp -s "$TMP/reference.stderr" "$TMP/actual.stderr"; then
            echo "Output mismatch in $label trial $trial (stderr)." >&2
            diff -u "$TMP/reference.stderr" "$TMP/actual.stderr" >&2 || true
            return 1
        fi
        printf '%s\t%s\n' "$label" "$(cat "$TMP/elapsed")" >> "$TMP/results.tsv"
        printf 'PASS %-10s trial %d/%d: %s s\n' "$label" "$trial" "$TRIALS" "$(cat "$TMP/elapsed")"
    done
}

measure CPython "$PYTHON" "$ROOT/benchmark/bench.py"
measure portable "$TMP/bench-portable"
measure native "$TMP/bench-native"

python3 - "$TMP/results.tsv" <<'PY'
import statistics
import sys
from collections import defaultdict
rows = defaultdict(list)
with open(sys.argv[1], encoding="utf-8") as f:
    for line in f:
        label, seconds = line.rstrip("\n").split("\t")
        rows[label].append(float(seconds))
print("\nMedian wall time (includes process startup):")
for label in ("CPython", "portable", "native"):
    values = rows[label]
    print(f"  {label:10} {statistics.median(values):.3f} s  (range {min(values):.3f}–{max(values):.3f} s)")
PY

echo "All outputs matched CPython byte-for-byte."
echo "Native flags: $NATIVE_FLAGS"
echo "Portable flags: $PORTABLE_FLAGS"
