# Contributing to PyToCp-Piler

Thanks for helping improve PyToCp-Piler. The project develops a broad, documented Python feature profile and a C++23 compiler/runtime; contributions are most useful when they include a reproducible case and keep compatibility claims tied to tests.

## Development setup

### Linux / macOS

Requirements: a GCC or Clang toolchain with C++23 support. Python is used as the reference interpreter by the differential tests.

```sh
make native
./build/pytocppiler --help
make test PYTHON=/path/to/python3.15
make test-python315-grammar PYTHON=/path/to/python3.15
```

`make test` runs the standard CPython differential fixtures and the `sys.exit()` boundary checks. The grammar target exercises the Python 3.15 syntax-specific cases. If you only have a different CPython version, the runner reports version-gated fixture skips; do not describe skips as passes.

### Windows

Build from a Visual Studio Developer Command Prompt with MSVC, or with GCC/Clang available on `PATH`:

```bat
build.bat
```

The Windows differential suite is `tests/run_tests_windows.sh`; it requires MinGW-w64 and Wine. It reports a skip when those dependencies are unavailable. See `DOCUMENTATION.md` for cross-compilation and runtime details.

## Making a change

1. **Reproduce the behavior.** For a compiler or runtime bug, add a small Python example that shows the issue.
2. **Use CPython as the oracle.** Keep expected stdout, stderr, and exit behavior grounded in the CPython version used by the test runner.
3. **Preserve Python integer semantics.** Python `int` values remain boxed as `pyrt::Val` so arbitrary-precision promotion is preserved. Do not add a raw fixed-width integer fast path without an explicit project decision and full overflow coverage.
4. **Keep generic dispatch safe.** Calls with mismatched shapes or kinds must continue through the generic path; a fast-path inference must not assume that all call sites are uniform.
5. **Document boundaries.** When adding a feature or changing a known limitation, update `DOCUMENTATION.md` and the relevant README or example index.
6. **Measure performance carefully.** The benchmark under `benchmark/` is workload-specific. Report toolchain, flags, input, repetitions, and output validation; do not generalize one result into a universal speed claim.

## Useful project map

- `src/compiler/` — lexer, parser, and C++ code generator.
- `src/cli/` — command-line application and compiler/build orchestration.
- `include/pytocppiler/` — shared compiler headers.
- `runtime/pyrt.hpp` — runtime used by generated programs.
- `examples/` — feature demonstrations and differential fixtures; see `examples/README.md`.
- `tests/` — test runners and pinned-oracle helpers; see `tests/README.md`.
- `benchmark/` — performance harness and reproduction notes.
- `docs/` — GitHub Pages landing site.

## Before opening a pull request

Run the tests relevant to your change, then check the patch for whitespace errors:

```sh
git diff --check
make test PYTHON=/path/to/python3.15
```

For a change that affects code generation or runtime semantics, run the full differential suite when the required interpreter is available. In the pull request description, include the behavior changed, tests run (including any skips), and any known limitation or performance impact.

Please avoid bundling unrelated formatting or generated build artifacts with compiler changes. Do not add a license header or change project licensing as part of a code patch unless the project owner has selected the license.
