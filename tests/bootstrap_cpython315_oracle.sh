#!/usr/bin/env bash
# Reproducibly build the CPython 3.15.2 parser/differential oracle used for
# the grammar audit recorded on 2026-11-06. Recheck Python.org's downloads
# page before future version-sensitive work; this script is intentionally
# pinned and does not claim 3.15.2 will remain the latest stable release.
set -euo pipefail

VERSION="3.15.2"
SHA256="8b5536d280142ecf6cdfe15d12a21ba1c65e300bbf7b28a8d0cdb849575797de"
BASE="${TMPDIR:-/tmp}/pytocppiler-cpython-$VERSION"
ARCHIVE="$BASE/Python-$VERSION.tar.xz"
SOURCE="$BASE/Python-$VERSION"
PYTHON="$SOURCE/python"
URL="https://www.python.org/ftp/python/$VERSION/Python-$VERSION.tar.xz"

if [ -x "$PYTHON" ]; then
    found="$($PYTHON -c 'import sys; print("{}.{}.{}".format(*sys.version_info[:3]))')"
    if [ "$found" = "$VERSION" ]; then
        printf '%s\n' "$PYTHON"
        exit 0
    fi
fi

mkdir -p "$BASE"
if [ ! -f "$ARCHIVE" ]; then
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$URL" -o "$ARCHIVE"
    elif command -v wget >/dev/null 2>&1; then
        wget -q "$URL" -O "$ARCHIVE"
    else
        echo "ERROR: install curl or wget to download the CPython source archive." >&2
        exit 2
    fi
fi
if command -v sha256sum >/dev/null 2>&1; then
    printf '%s  %s\n' "$SHA256" "$ARCHIVE" | sha256sum -c - >&2
elif command -v shasum >/dev/null 2>&1; then
    found_sha="$(shasum -a 256 "$ARCHIVE" | awk '{print $1}')"
    if [ "$found_sha" != "$SHA256" ]; then
        echo "ERROR: SHA-256 mismatch for $ARCHIVE" >&2
        exit 1
    fi
    echo "$ARCHIVE: OK" >&2
else
    echo "ERROR: install sha256sum or shasum to verify the CPython source archive." >&2
    exit 2
fi

rm -rf "$SOURCE"
mkdir -p "$SOURCE"
tar -xf "$ARCHIVE" -C "$SOURCE" --strip-components=1
cd "$SOURCE"
if ! ./configure --prefix="$BASE/install" --without-ensurepip --disable-test-modules > "$BASE/configure.log" 2>&1; then
    tail -80 "$BASE/configure.log" >&2
    exit 1
fi
if ! make -j"${JOBS:-2}" > "$BASE/make.log" 2>&1; then
    tail -120 "$BASE/make.log" >&2
    exit 1
fi

found="$("$PYTHON" -c 'import sys; print("{}.{}.{}".format(*sys.version_info[:3]))')"
if [ "$found" != "$VERSION" ]; then
    echo "ERROR: expected CPython $VERSION after build, got $found." >&2
    exit 1
fi
printf '%s\n' "$PYTHON"
