# Compiler-engineering discussion draft

**Proposed title:** A comprehension is a scope: where should a transpiler represent it?

I have been implementing Python-to-C++ code generation and hit a design point that looks deceptively small: list, set, and dict comprehension targets do not leak into the surrounding function/module, but the outermost iterable is evaluated there. Closures created inside the comprehension capture its target cell, while a walrus in the body writes to the containing real function/module scope.

A lowering that emits an ordinary C++ loop and gives the target a generated name avoids a spelling collision, but it does not give free-variable analysis, closure resolution, or walrus routing a lexical boundary. I instead added synthetic comprehension scope nodes before local/free-reference analysis and map each comprehension expression to its node during emission. Generator expressions share the scope-analysis concepts, but keep their deferred evaluation timing.

The focused differential fixture covers same-name outer iterables, nested scopes, `global`/`nonlocal` shadowing, closures, and walrus writes against CPython 3.15.2. The full grammar/runtime profile remains incomplete, so this is a design discussion rather than a claim of general Python compatibility.

**Questions for compiler engineers:**

1. Do you model comprehensions as synthetic scopes, lower them into helper functions, or attach a binding environment to the expression node?
2. Where do you place scope creation relative to lambda hoisting and type inference?
3. How do you keep debug locations and exception/traceback behavior useful after lowering?
4. Which tests caught the most subtle closure or evaluation-order bugs in your implementation?

Relevant implementation and test references: `src/compiler/codegen.cpp`, `examples/comprehension_scope_isolation.py`, and `tests/run_python315_syntax_tests.sh`.

**Posting note:** adapt this draft to the target forum's self-promotion and formatting rules, and link the repository only after confirming the public URL.
