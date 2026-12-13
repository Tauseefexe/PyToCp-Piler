#!/usr/bin/env bash
# One-shot setup for the Windows cross-compile + Wine regression suite
# (tests/run_tests_windows.sh). Exists because this sandbox environment
# does NOT persist installed system packages across session/turn
# boundaries (only files under the workspace root survive), so the
# MinGW-w64 cross-compiler and Wine need to be reinstalled from scratch
# fairly often. Previously this was rediscovered by hand each time
# (noticing the SKIP message, then manually running apt-get) - this
# script just makes that single, known, idempotent step a one-liner
# instead of something to remember how to do.
#
# Also intentionally does NOT try to persist/restore the actual Wine
# *prefix* (the fake C: drive under $WINEPREFIX) into the workspace: a
# freshly-initialized prefix is ~770MB uncompressed and ~225MB even
# gzip'd, both far beyond what this workspace's snapshot mechanism can
# hold alongside the actual source tree (~128MB/10,000-file budget) -
# attempting to keep it would risk crowding out real project files for
# no benefit, since run_tests_windows.sh's own warm-up step (see its
# comment) now absorbs the first-run Wine flakiness automatically every
# time regardless of whether the prefix is fresh or already warm.
set -euo pipefail

NEED_INSTALL=0
if ! command -v x86_64-w64-mingw32-g++ > /dev/null 2>&1; then
    echo "x86_64-w64-mingw32-g++ not found - will install g++-mingw-w64-x86-64"
    NEED_INSTALL=1
fi
if ! command -v wine > /dev/null 2>&1; then
    echo "wine not found - will install wine/wine64"
    NEED_INSTALL=1
fi

if [ "$NEED_INSTALL" -eq 1 ]; then
    sudo apt-get update -qq
    sudo apt-get install -y g++-mingw-w64-x86-64 wine wine64
else
    echo "Toolchain already present - nothing to install."
fi

command -v x86_64-w64-mingw32-g++ > /dev/null 2>&1 || { echo "ERROR: x86_64-w64-mingw32-g++ still not on PATH after install" >&2; exit 1; }
command -v wine > /dev/null 2>&1 || { echo "ERROR: wine still not on PATH after install" >&2; exit 1; }
echo "OK: toolchain ready ($(x86_64-w64-mingw32-g++ --version | head -1); $(wine --version))"
