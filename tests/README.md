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
3. `run_ctypes_tests.sh native` — native ctypes/FFI behavior against CPython.

`make test-python315-grammar` runs the targeted Python 3.15 grammar and
compile-time restriction checks, the Unicode/source-encoding C++ helper tests,
and 18 exact-output runtime fixture differentials. The focused runtime fixtures
cover eager-comprehension target isolation, closure and walrus binding, async
iteration/comprehensions (including lambda and nested-def defaults, decorators,
filters, set/dict results, and multiple async clauses), PEP 798 comprehension
unpacking, `t`-strings, Unicode identifier/NFKC behavior,
starred-subscript indices, assignment-target evaluation order (including nested
slice targets in assignments, loops, comprehensions, lambdas, and async awaits),
and source encodings. Source-encoding fixtures deliberately remain
unprefixed so their BOM and PEP 263 cookie stay at the start of the file. Set
`PYTHON` explicitly when testing version-specific syntax. On older
interpreters, fixtures gated on Python 3.15 are reported as skipped; a skipped
test is not a pass.

The source-file decoder currently handles UTF-8 (including a UTF-8 BOM),
ASCII, ISO-8859-1/Latin-1, and Windows-1252 cookies. Other valid Python codecs
are diagnosed as unsupported rather than silently decoded with the wrong
character set; this remains an explicit lexical-coverage limitation. Some
fixtures assert exact exception text, which can change between CPython
releases. The runner normalizes only three known CPython 3.13/3.14 reference
messages to the project's CPython 3.15 target wording; it never changes the
program output. Use the pinned 3.15.2 oracle for the authoritative full
comparison.

## Windows

`run_tests_windows.sh` cross-compiles the fixtures to Windows x64 with MinGW-w64 and executes them under Wine. It requires `x86_64-w64-mingw32-g++` and Wine, and reports a skip when either tool is absent. The test script normalizes Windows console line endings before comparing output.

## Reference interpreter

`bootstrap_cpython315_oracle.sh` builds the pinned, checksum-verified CPython 3.15.2 interpreter used for differential verification. It prints the resulting executable path. Recheck the official CPython release page before changing the pin.

## Grammar coverage inventory and gate

`docs/PYTHON_3_15_2_GRAMMAR_COVERAGE.md` is generated from the pinned CPython 3.15.2 `Grammar/python.gram` using the PEG parser shipped in that same source tree. It inventories every rule and PEG alternative, including nested alternatives, and joins them with independent lexer/parser/AST/semantics/codegen/tests/CPython-verification statuses from `docs/python315_grammar_status.json`. Production-level summaries never propagate to PEG alternatives; alternatives remain `not_assessed` unless their own evidence entry exists. The complete row-level inventory is `docs/python315_grammar_coverage.csv`.

Regenerate it with `make python315-grammar-report` after setting `CPYTHON_SOURCE` if the source tree is outside the script's default `/tmp` path. `make check-python315-grammar-coverage` is intentionally a strict completion gate and currently fails while any applicable production/alternative stage is unassessed, partial, or unsupported. A parser acceptance result alone does not mark later stages complete.

This is a syntax inventory, not a claim of full runtime or standard-library compatibility.

## Fixture conventions

- Every root-level `examples/*.py` file is discovered automatically by
  `run_tests.sh`; add regression fixtures there and select them by basename
  for a focused run (for example,
  `bash tests/run_tests.sh yield_expression_positions`).
- Add a small `.py` regression example for each behavior change and keep the program deterministic where practical.
- Use the same source program for PyToCp-Piler and CPython comparison.
- For a deliberate compatibility difference, place a focused case in `examples/known_limitations/` and document the reason in `DOCUMENTATION.md` rather than disguising it as a passing differential test.
- Update the recorded test counts and interpreter version in the project docs only after rerunning the relevant suites.
