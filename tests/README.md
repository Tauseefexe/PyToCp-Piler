# Test suites

PyToCp-Piler uses CPython as the behavioral oracle for its documented language profile. The normal runner compares generated-program stdout, stderr, and exit status with the selected interpreter.

## Run the suites

From the repository root:

```sh
make native
PYTHON=/path/to/python3.15 make test
PYTHON=/path/to/python3.15 make test-python315-grammar
```

`make test` runs:

1. `run_tests.sh` — the cross-platform differential fixture suite.
2. `test_sys_exit_boundaries.sh` — exit codes, `SystemExit`, and boundary cases.

`make test-python315-grammar` runs the Python 3.15 grammar and compile-time
restriction checks. Set `PYTHON` explicitly when testing version-specific
syntax. On older interpreters, fixtures gated on Python 3.15 are reported as
skipped; a skipped test is not a pass. Some fixtures assert exact exception
text, which can change between CPython releases, so use the pinned reference
interpreter for the authoritative full comparison.

## Windows

`run_tests_windows.sh` cross-compiles the fixtures to Windows x64 with MinGW-w64 and executes them under Wine. It requires `x86_64-w64-mingw32-g++` and Wine, and reports a skip when either tool is absent. The test script normalizes Windows console line endings before comparing output.

## Reference interpreter

`bootstrap_cpython315_oracle.sh` builds the pinned, checksum-verified CPython 3.15.2 interpreter used for the latest recorded full differential run. It prints the resulting executable path. Recheck the official CPython release page before changing the pin.

## Fixture conventions

- Add a small `.py` regression example for each behavior change and keep the program deterministic where practical.
- Use the same source program for PyToCp-Piler and CPython comparison.
- For a deliberate compatibility difference, place a focused case in `examples/known_limitations/` and document the reason in `DOCUMENTATION.md` rather than disguising it as a passing differential test.
- Update the recorded test counts and interpreter version in the project docs only after rerunning the relevant suites.
