#!/usr/bin/env bash
# Non-gating runtime benchmark: equivalent calls into the same host shared
# library via direct C++, the guarded generated c_int accumulation kernel, and CPython ctypes.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
PYTHON="${PYTHON:-python3}"
CC="${CC:-cc}"
if [[ -z "${CXX:-}" ]]; then CXX="$(command -v g++ || command -v clang++ || true)"; fi
ITERATIONS="${FFI_BENCH_ITERS:-3000000}"
TRIALS="${FFI_BENCH_TRIALS:-5}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [[ ! -x "$PILER" ]]; then
    echo "ERROR: $PILER is missing; run 'make native' first." >&2
    exit 2
fi
for tool in "$PYTHON" "$CC" "$CXX"; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: required tool '$tool' was not found." >&2
        exit 2
    fi
done

CC_VERSION="$("$CC" --version 2>/dev/null | head -n 1)"
CXX_VERSION="$("$CXX" --version 2>/dev/null | head -n 1)"
case "$CXX_VERSION" in
    *clang*|*Clang*) CXX_OPT_FLAGS=(-O3 -march=native -funroll-loops) ;;
    *)               CXX_OPT_FLAGS=(-O3 -march=native -flto -funroll-loops) ;;
esac
if [[ "$(uname -s)" == "Linux" ]]; then CXX_OPT_FLAGS+=(-fno-plt); fi
CXX_OPT_FLAGS_TEXT="${CXX_OPT_FLAGS[*]}"

"$CC" -std=c11 -O2 -fPIC -shared "$ROOT/tests/ffi/fixture.c" \
    -o "$WORK/libctypes_fixture.so" || exit 1
"$PYTHON" - "$ROOT/tests/ffi/benchmark.py.in" \
        "$ROOT/tests/ffi/direct_benchmark.cpp.in" "$WORK/libctypes_fixture.so" \
        "$ITERATIONS" "$WORK/ctypes_bench.py" "$WORK/direct_bench.cpp" <<'PY'
import json
import pathlib
import sys

py_template = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
cpp_template = pathlib.Path(sys.argv[2]).read_text(encoding="utf-8")
library_path = json.dumps(sys.argv[3])
iterations = sys.argv[4]
pathlib.Path(sys.argv[5]).write_text(
    py_template.replace('"@DLL_PATH@"', library_path).replace("@ITERATIONS@", iterations),
    encoding="utf-8",
)
pathlib.Path(sys.argv[6]).write_text(
    cpp_template.replace("@ITERATIONS@", iterations), encoding="utf-8"
)
PY

if ! CXX="$CXX" "$PILER" build --release "$WORK/ctypes_bench.py" > "$WORK/piler-build.log" 2>&1; then
    echo "ERROR: could not build the generated FFI benchmark:" >&2
    cat "$WORK/piler-build.log" >&2
    exit 1
fi
if ! "$CXX" -std=c++23 -Wall -Wextra "${CXX_OPT_FLAGS[@]}" "$WORK/direct_bench.cpp" \
        -L"$WORK" "-Wl,-rpath,$WORK" -lctypes_fixture -o "$WORK/direct_bench" 2> "$WORK/direct-build.log"; then
    echo "ERROR: could not build the direct C++ benchmark:" >&2
    cat "$WORK/direct-build.log" >&2
    exit 1
fi

CC_VERSION="$CC_VERSION" CXX_VERSION="$CXX_VERSION" CXX_OPT_FLAGS_TEXT="$CXX_OPT_FLAGS_TEXT" \
    "$PYTHON" - "$PYTHON" "$WORK/ctypes_bench.py" "$WORK/direct_bench" \
        "$WORK/ctypes_bench" "$ITERATIONS" "$TRIALS" <<'PY'
import os
import platform
import statistics
import subprocess
import sys
import time

python, cpython_script, direct_cpp, generated, iterations, trials = sys.argv[1:]
iterations, trials = int(iterations), int(trials)
commands = [
    ("CPython ctypes", [python, cpython_script]),
    ("Direct C++", [direct_cpp]),
    ("Generated c_int kernel", [generated]),
]
timings = {label: [] for label, _ in commands}
checksums = {label: set() for label, _ in commands}

print("ctypes scalar-call benchmark (non-gating; process startup included)")
print(f"Platform: {platform.platform()} | machine: {platform.machine()} | processor: {platform.processor() or 'unknown'}")
print(f"Python: {platform.python_version()} | iterations/run: {iterations:,} | trials: {trials}")
print(f"C compiler: {os.environ['CC_VERSION']} | fixture flags: -std=c11 -O2 -fPIC -shared")
print(f"C++ compiler: {os.environ['CXX_VERSION']}")
print(f"Generated/direct release optimization flags: {os.environ['CXX_OPT_FLAGS_TEXT']}")
print("")

for trial in range(trials):
    order = commands[trial % len(commands):] + commands[:trial % len(commands)]
    for label, command in order:
        start = time.perf_counter()
        result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        elapsed = time.perf_counter() - start
        if result.returncode != 0:
            sys.stderr.write(result.stderr)
            raise SystemExit(f"{label} benchmark exited with status {result.returncode}")
        checksum = result.stdout.strip()
        timings[label].append(elapsed)
        checksums[label].add(checksum)

if any(len(values) != 1 for values in checksums.values()):
    raise SystemExit(f"inconsistent checksum across trials: {checksums}")
if len({next(iter(values)) for values in checksums.values()}) != 1:
    raise SystemExit(f"benchmark implementations disagree on checksum: {checksums}")

medians = {label: statistics.median(values) for label, values in timings.items()}
print("Implementation          median (s)   M calls/s   relative to CPython ctypes")
for label, _ in commands:
    median = medians[label]
    throughput = iterations / median / 1_000_000
    relative = medians["CPython ctypes"] / median
    print(f"{label:22} {median:10.4f}   {throughput:8.2f}            {relative:9.2f}x")
print(f"Checksum: {next(iter(checksums['Direct C++']))}")
print("Note: timings are machine/compiler-specific and include process startup; no CI threshold is applied.")
PY
