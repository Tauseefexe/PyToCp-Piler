#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPILER="${PYTOCPILER:-$ROOT/build/pytocppiler}"
SOURCE="$ROOT/examples/terminal_demo.py"

if [[ ! -x "$COMPILER" ]]; then
    echo "Building PyToCp-Piler..."
    make -C "$ROOT" native
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
cp "$SOURCE" "$TMP/terminal_demo.py"

echo '+ ./build/pytocppiler --version'
"$COMPILER" --version

echo '+ ./build/pytocppiler check examples/terminal_demo.py'
"$COMPILER" check "$SOURCE"

echo '+ ./build/pytocppiler transpile examples/terminal_demo.py -o /tmp/terminal_demo.cpp'
"$COMPILER" transpile "$TMP/terminal_demo.py" -o "$TMP/terminal_demo.cpp"

echo '+ ./build/pytocppiler run examples/terminal_demo.py'
"$COMPILER" run "$TMP/terminal_demo.py"
