#!/usr/bin/env bash
# Focused scalar ctypes/FFI integration checks. The same C fixture is built
# as a host shared library and (for --windows) a Windows x64 DLL; CPython's
# host ctypes run supplies the differential output for both generated builds.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PILER="$ROOT/build/pytocppiler"
PYTHON="${PYTHON:-python3}"
MODE="${1:-native}"
TEMPLATE="$ROOT/tests/ffi/typed_calls.py.in"
FIXTURE="$ROOT/tests/ffi/fixture.c"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [[ ! -x "$PILER" ]]; then
    echo "ERROR: $PILER is missing; run 'make native' first." >&2
    exit 2
fi
if ! command -v "$PYTHON" >/dev/null 2>&1; then
    echo "ERROR: CPython executable '$PYTHON' was not found; set PYTHON to the target interpreter." >&2
    exit 2
fi

make_source() {
    local dll_path="$1"
    local output="$2"
    "$PYTHON" - "$TEMPLATE" "$dll_path" "$output" <<'PY'
import json
import pathlib
import sys

template = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
path_literal = json.dumps(sys.argv[2])
pathlib.Path(sys.argv[3]).write_text(
    template.replace('"@DLL_PATH@"', path_literal), encoding="utf-8"
)
PY
}

compare_outputs() {
    local label="$1"
    local actual_out="$2"
    local actual_err="$3"
    local actual_status="$4"
    local ok=1
    if [[ "$REF_STATUS" -ne "$actual_status" ]]; then
        echo "  FAIL: exit status differs (CPython $REF_STATUS, generated $actual_status)"
        ok=0
    fi
    if ! diff -u "$WORK/reference.out" "$actual_out"; then
        echo "  FAIL: stdout differs ($label)"
        ok=0
    fi
    if ! diff -u "$WORK/reference.err" "$actual_err"; then
        echo "  FAIL: stderr differs ($label)"
        ok=0
    fi
    if [[ "$ok" -eq 1 ]]; then
        echo "  PASS: $label matches CPython stdout, stderr, and exit status"
        return 0
    fi
    return 1
}

build_host_reference() {
    local cc="${CC:-cc}"
    if ! command -v "$cc" >/dev/null 2>&1; then
        echo "ERROR: C compiler '$cc' was not found; set CC to a C11 compiler." >&2
        return 2
    fi
    "$cc" -std=c11 -O2 -fPIC -shared "$FIXTURE" -o "$WORK/libctypes_fixture.so" || return 1
    make_source "$WORK/libctypes_fixture.so" "$WORK/reference.py" || return 1
    "$PYTHON" "$WORK/reference.py" > "$WORK/reference.out" 2> "$WORK/reference.err"
    REF_STATUS=$?
    return 0
}

case "$MODE" in
    native)
        if [[ -z "${CXX:-}" ]]; then CXX="$(command -v g++ || command -v clang++ || true)"; fi
        if [[ -z "${CXX:-}" ]]; then
            echo "ERROR: no GCC/Clang C++ compiler found; set CXX to a C++23 compiler." >&2
            exit 2
        fi
        echo "=== ctypes scalar FFI (native host) ==="
        build_host_reference || exit $?
        if ! "$PILER" transpile "$WORK/reference.py" -o "$WORK/generated.cpp" > "$WORK/transpile.log" 2>&1; then
            echo "  FAIL: transpile error"
            cat "$WORK/transpile.log"
            exit 1
        fi
        if ! CXX="$CXX" "$PILER" build --release "$WORK/reference.py" > "$WORK/build.log" 2>&1; then
            echo "  FAIL: CLI generated-program build error (including runtime link flags)"
            cat "$WORK/build.log"
            exit 1
        fi
        "$WORK/reference" > "$WORK/actual.out" 2> "$WORK/actual.err"
        ACTUAL_STATUS=$?
        compare_outputs "native typed calls plus generic argument dispatch" \
            "$WORK/actual.out" "$WORK/actual.err" "$ACTUAL_STATUS"
        ;;
    windows)
        MINGW_CC="${MINGW_CC:-x86_64-w64-mingw32-gcc}"
        MINGW_CXX="${MINGW_CXX:-x86_64-w64-mingw32-g++}"
        if ! command -v "$MINGW_CC" >/dev/null 2>&1 || ! command -v "$MINGW_CXX" >/dev/null 2>&1; then
            echo "SKIP: MinGW-w64 x64 C/C++ compilers are not on PATH; Windows FFI test not run."
            exit 0
        fi
        if ! command -v wine >/dev/null 2>&1; then
            echo "SKIP: Wine is not on PATH; Windows FFI executable was not run."
            exit 0
        fi
        echo "=== ctypes scalar FFI (Windows x64 DLL via MinGW/Wine) ==="
        build_host_reference || exit $?
        mkdir -p "$WORK/windows"
        if ! "$MINGW_CC" -std=c11 -O2 -shared "$FIXTURE" \
                -o "$WORK/windows/ctypes_fixture.dll"; then
            echo "  FAIL: MinGW could not build the Windows test DLL"
            exit 1
        fi
        make_source "ctypes_fixture.dll" "$WORK/windows.py"
        if ! CXX="$MINGW_CXX" "$PILER" build --windows --release "$WORK/windows.py" > "$WORK/windows-build.log" 2>&1; then
            echo "  FAIL: CLI Windows-target build error"
            cat "$WORK/windows-build.log"
            exit 1
        fi
        cp "$WORK/windows/ctypes_fixture.dll" "$WORK/ctypes_fixture.dll"
        export WINEPREFIX="${WINEPREFIX:-${HOME}/.cache/pytocppiler-wine-prefix}"
        export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-${HOME}/.cache/pytocppiler-wine-xdg-runtime}"
        export WINEDEBUG="${WINEDEBUG:--all}"
        mkdir -p "$XDG_RUNTIME_DIR"
        wineboot --init >/dev/null 2>&1 || true
        wineserver -w >/dev/null 2>&1 || true
        (cd "$WORK" && wine ./windows.exe) > "$WORK/windows.out.raw" 2> "$WORK/windows.err.raw"
        ACTUAL_STATUS=$?
        sed 's/\r$//' "$WORK/windows.out.raw" > "$WORK/windows.out"
        sed 's/\r$//' "$WORK/windows.err.raw" > "$WORK/windows.err"
        compare_outputs "Windows x64 .exe via Wine" \
            "$WORK/windows.out" "$WORK/windows.err" "$ACTUAL_STATUS"
        ;;
    *)
        echo "Usage: $0 [native|windows]" >&2
        exit 2
        ;;
esac
