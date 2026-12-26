# Python 3.15.2 grammar mission — progress checkpoint

**Specification pin:** CPython 3.15.2 source/interpreter at `/tmp/pytocppiler-cpython-3.15.2/Python-3.15.2`. Grammar, token, and ASDL hashes are recorded in `python315_grammar_status.json`; the coverage tool validates them before generating evidence.

## Completed in the latest implementation cycle

- Extended `AssignTarget` to represent subscript, slice, and attribute leaves inside nested assignment/loop/comprehension targets, with deep cloning and explicit expression/name visitors.
- Updated parser paths for leading-name nested targets and expression-converted parenthesized targets, including the single parenthesized slice-store case; rejected a function-call target rather than accepting it as a valid assignment target.
- Added ordered slice stores for unpack targets. RHS/unpacking is evaluated first, then each target is processed left-to-right; each slice target evaluates receiver, present start/stop/step bounds, then invokes the runtime store.
- Added per-expression lowering slots for lambdas and awaits in nested target receiver/index/bound expressions. These are emitted where the target is actually evaluated, including once per loop/comprehension iteration, after earlier destructuring targets have run.
- Completed the relevant traversal updates for cloning, scope/free-variable collection, walrus discovery, call-site inference, fast-path write checks, module-alias rewriting, comprehension traversal, and code generation.
- Expanded `examples/assignment_target_order.py` with side-effecting subscript/slice unpack targets, parenthesized single-slice assignment, `for` and comprehension slice targets, lambda-default ordering, and async awaited slice bounds. Added an invalid function-call target syntax regression.
- Updated the grammar evidence notes only after the focused tests passed. The assignment/subscript/slice productions remain `partial`; this work does not imply full assignment or subscript coverage.
- Audited and verified the single `pass_stmt` production and its `pass_stmt/a1` alternative across lexer, parser, AST, semantics, codegen, tests, and CPython 3.15.2 verification.

## Validation evidence

- `make quick` succeeded after the AST/parser/codegen changes.
- `PYTHON=/tmp/pytocppiler-cpython-3.15.2/Python-3.15.2/python CXX=g++ make test-python315-grammar` passed: Unicode/source-encoding C++ helper tests; valid and invalid syntax checks (including the invalid nested call target); and **11/11** exact-output CPython 3.15.2 differentials.
- The complete 114-example corpus was checked against the pinned CPython 3.15.2 oracle: the long run recorded 109 passing fixtures before reaching the tool's 30-minute limit; the final five fixtures (`typing_module`, `unbound_local_error`, `variables`, `walrus`, `with_stmt`) then passed in a separate batch. Thus all 114 fixtures passed with no failures or skips.
- `tests/test_sys_exit_boundaries.sh` passed all 23 comparisons. `tests/run_ctypes_tests.sh native` passed native typed/generic-call comparisons.
- The regenerated grammar inventory contains 278 productions and 1,042 PEG alternatives. `make check-python315-grammar-coverage` still exits 1 as intended: **9,217** production/alternative stage entries remain unverified/not-applicable, and **5** cross-cutting milestones are not `VERIFIED`.

## Known boundaries

- This slice only verifies representative assignment-target paths. The entire assignment, `for`, comprehension, subscript, slice, augmented-assignment, and invalid-target grammar/semantic matrices remain incomplete.
- Constant-slice identity optimization, all `slice` API behavior, every custom/built-in target interaction, and exhaustive error wording are not verified.
- Source decoding remains limited to UTF-8 (with/without BOM), ASCII, Latin-1, and Windows-1252; other valid Python codecs remain explicit lexical gaps.
- Most grammar production/alternative stages are still `not_assessed` or partial. Do not claim complete Python 3.15.2 syntax, runtime, or standard-library compatibility.

## Next implementation step

Regenerate/check the auditable inventory after the verified status-note edits, record the strict gate's current incomplete count, then select the next concrete uncovered production/alternative directly from `docs/python315_grammar_coverage.csv`. Continue with implementation and pinned-oracle regressions; do not promote stage or milestone status beyond its evidence.
