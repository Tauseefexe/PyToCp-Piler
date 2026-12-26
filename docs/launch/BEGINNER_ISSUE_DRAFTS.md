# Beginner-friendly issue drafts

These are copy-ready drafts for GitHub Issues. They have **not** been created remotely. Suggested labels are shown; create the labels if the repository does not already have them.

## 1. Add an eager-comprehension walrus syntax regression matrix

**Labels:** `good first issue`, `tests`, `python-3.15`

The compiler recently isolated list/dict/set-comprehension iteration targets. Add focused accepted/rejected cases to `tests/run_python315_syntax_tests.sh` and compare them with the pinned CPython 3.15.2 oracle.

**Acceptance criteria**
- Cover a walrus assigning to a non-target name in an eager comprehension.
- Cover CPython's rejection when an assignment expression rebinds a current comprehension target.
- Include at least one nested-comprehension case.
- Keep expected diagnostics aligned with the pinned interpreter; do not change compiler behavior in this tests-only issue.

**Good first task because:** the syntax harness already has `check_accepted` and `check_rejected` helpers and the change can be reviewed independently.

## 2. Document `inspect` with a real example

**Labels:** `good first issue`, `documentation`

Add a short Quick Start section showing `pytocppiler inspect examples/terminal_demo.py`, the kind of summary it prints, and when to use `inspect` instead of `check` or `transpile`.

**Acceptance criteria**
- Run the command against the current preview build and paste only observed output.
- Link to the complete CLI reference in `DOCUMENTATION.md`.
- Keep the description clear that `inspect` summarizes the source; it does not execute the program.

## 3. Add a standalone-output smoke test

**Labels:** `good first issue`, `tests`, `build`

Add a small test that transpiles `examples/terminal_demo.py` with `--standalone`, compiles the emitted single `.cpp` file from a temporary directory, runs it, and compares stdout with CPython.

**Acceptance criteria**
- The test must not depend on the repository's `runtime/` include path after transpilation.
- Use a temporary directory and clean up only files created by the test.
- Report an explicit skip when the C++23 compiler is missing; do not count a skip as a pass.

## 4. Improve the examples index with a difficulty tag

**Labels:** `good first issue`, `documentation`

Add a compact “start here” path to `examples/README.md` for beginners, with 4–6 examples in dependency order (basic output, functions, containers, errors, then a small transpilation demo).

**Acceptance criteria**
- Every referenced example file exists.
- The wording does not imply that the examples represent full CPython coverage.
- Keep the feature map and existing test conventions intact.
