# PyToCp-Piler — Full Documentation

This is the project guide for PyToCp-Piler: its Python-to-C++23 workflow,
compiler/runtime design, feature profile, build and deployment options,
benchmarks, CPython differential results, and compatibility boundaries.
Use it to see what the tool is designed for, how to get a native executable,
and which language/runtime behaviors have been verified.

## Table of contents

1. [Overview](#1-overview)
2. [What it supports (summary)](#2-what-it-supports-summary)
3. [How it works (pipeline)](#3-how-it-works-pipeline)
4. [Measured performance](#4-measured-performance)
5. [Building](#5-building)
   - 5.1 [Quick build (`make quick` / `quickbuild.bat`)](#51-quick-build-make-quick--quickbuildbat)
6. [Usage](#6-usage)
7. [Repository layout](#7-repository-layout)
8. [Implemented feature reference](#8-implemented-feature-reference)
   - 8.1 [Literals & basic types](#81-literals--basic-types)
   - 8.2 [Operators](#82-operators)
   - 8.3 [Control flow](#83-control-flow)
   - 8.4 [Functions](#84-functions)
   - 8.5 [`lambda` and first-class functions](#85-lambda-and-first-class-functions)
   - 8.6 [Strings & f-strings](#86-strings--f-strings)
   - 8.7 [Containers](#87-containers)
   - 8.8 [Comprehensions](#88-comprehensions)
   - 8.9 [`input()` / `print()`](#89-input--print)
   - 8.10 [Built-in functions](#810-built-in-functions)
   - 8.11 [Classes (`class` statement)](#811-classes-class-statement)
     - 8.11.1 [Operator-overloading dunder methods](#8111-operator-overloading-dunder-methods--tier-implemented-with-documented-limitations)
   - 8.12 [Imports (`import` statement)](#812-imports-import-statement)
   - 8.13 [`with` statement](#813-with-statement)
   - 8.14 [`match` statement (structural pattern matching)](#814-match-statement-structural-pattern-matching)
   - 8.15 [Additional built-in types: `bytes`, `bytearray`, `frozenset`, `complex`](#815-additional-built-in-types-bytes-bytearray-frozenset-complex--tier-fully-implemented-and-tested)
   - 8.16 [`async def` / `await` (asyncio)](#816-async-def--await-asyncio--tier-real-concurrency-core-verified)
   - 8.17 [Generators, async generators, and yield expressions](#817-generators-async-generators-and-yield-expressions)
9. [Scope & honest limitations](#9-scope--honest-limitations)
10. [Recently closed gaps (changelog of fixes)](#10-recently-closed-gaps-changelog-of-fixes)
11. [Remaining gaps punch-list (ground truth, tracked by severity)](#11-remaining-gaps-punch-list-ground-truth-tracked-by-severity)
    - 11.1 [🔴 Correctness bugs (silently wrong — all currently fixed)](#111--correctness-bugs-silently-wrong--all-currently-fixed)
    - 11.2 [🟠 Runtime errors where CPython succeeds](#112--runtime-errors-where-cpython-succeeds)
    - 11.3 [🟡 Extremely common, not yet supported](#113--extremely-common-not-yet-supported)
    - 11.4 [🟢 Common but lower-urgency](#114--common-but-lower-urgency)
    - 11.5 [⚪ Large, deliberately out-of-scope language areas](#115--large-deliberately-out-of-scope-language-areas)
12. [Suggested next order of attack](#12-suggested-next-order-of-attack)

---

## 1. Overview

**Python in. Native C++ out.** PyToCp-Piler is an ahead-of-time compiler
with broad, documented coverage across application-level Python features. It
translates supported Python programs into inspectable C++23 source and can
build that source into native executables. The generated application
uses PyToCp-Piler's own C++ runtime rather than embedding a CPython
interpreter. GCC, Clang, and (on Windows) MSVC can build generated programs;
section 5 covers compiler discovery and target-specific requirements.

Its distinctive value is the path from a familiar `.py` input to a
reviewable C++ artifact and native deployment, without requiring a manual
C++ rewrite or Cython-specific annotations for the implemented profile.
Python-style dynamic values remain available through the runtime. The
general Python-integer path uses boxed `Val` values and preserves BigInt
promotion. Restricted, guarded int64 specializations can use raw C++
integers when analysis proves the shape and range checks preserve a generic
fallback; proven `float`/`bool` paths and eligible function calls can also
use specialized C++ code. Use `--standalone` when you want the runtime
embedded into one generated `.cpp` file.

### When PyToCp-Piler is a good fit

Choose PyToCp-Piler when generated C++ is useful to your workflow—for
inspection, archiving, native builds, or deployment with its C++ runtime—and
your program fits the documented feature profile. The other tools are strong
choices for different priorities:

- [Nuitka](https://nuitka.net/user-documentation/user-manual.html) for its
  CPython-compatible application compilation and distribution workflow.
- [Cython](https://cython.readthedocs.io/en/latest/src/quickstart/overview.html)
  for extension modules, C/C++ interoperability, or typed hot spots.
- [Pythran](https://pythran.readthedocs.io/en/latest/MANUAL.html) for
  scientific/numerical kernels and NumPy-heavy code; Pythran can also emit
  raw C++, but its main optimization focus is numerical computing.
- [PyPy](https://doc.pypy.org/en/latest/architecture.html) when you want to
  run existing Python with a JIT-enabled implementation instead of building
  a C++ executable ahead of time.

These are different trade-offs, not a universal ranking. We have not run
head-to-head benchmarks against those tools; the included benchmark compares
one generated workload with CPython only.

The Python transpiler accepts source files with a **`.py` extension**.
`.mx` and `.max` are explicitly rejected and reserved for the future Max
language.

PyToCp-Piler implements a substantial, evolving Python feature profile—not
the full Python language or standard library. Constructs it recognizes but
does not support should be rejected with a clear source location rather than
silently guessed. Known semantic narrowings and runtime gaps are also
tracked explicitly: see section 9 for scope and section 11 for the gap
tracker; section 10 records prior fixes. Incorrect generated behavior is
treated as a correctness bug, not as supported behavior.

## 2. What it supports (summary)

- **Literals & types**: Python `int` values normally use a boxed runtime
  representation with int64-sized checked cases and transparent BigInt
  promotion. The ordinary integer overload remains boxed; restricted,
  guarded int64 bodies can use raw locals only when proven safe, with
  out-of-range inputs or overflow falling back to the generic `Val` path.
  The BigInt regression fixtures cover arithmetic, match patterns, enum
  values, byte conversions, and exit-status handling. Proven `float`/`bool`
  values can use native storage and eligible functions can receive
  specialized overloads; other edge-case narrowings are documented by
  feature.
  Plus `list`, `tuple`, `dict`, `set`, `frozenset`, `bytes`, `bytearray`,
  and `complex` (section 8.15).
- **Operators**: the implemented profile covers arithmetic (`+ - * / // % **`),
  chained comparisons (e.g. `0 < x < 10`), boolean (`and or not`), identity,
  membership, and bitwise operators (including augmented forms). Python-style
  semantics are the target—for example, `//` floors, `%` follows the sign of
  the divisor, and `/` produces a `float`; per-type and edge-case narrowings
  are documented in sections 8 and 9.
- **Control flow**: `if` / `elif` / `else` (arbitrarily nested), `while`,
  `for x in range(...)`, `for x in <list/tuple/dict/set/str>`, `break`,
  `continue`, `for`/`while ... else`, `assert`, `del` (item/slice),
  chained assignment, the walrus operator (`:=`), ternary expressions.
- **Functions**: `def`, recursion (direct and mutual), nested function
  definitions (real closures — a nested function can read and, with
  `nonlocal`, rebind variables from an enclosing function), default
  argument values, `*args`, `**kwargs`, keyword arguments at call sites,
  call-site `*`/`**` argument spreading, `lambda` (anonymous functions with
  defaults/`*args`/`**kwargs`/closures/recursion), and general first-class
  function values (storing/passing/returning/calling through any function
  dynamically). **Generators** use true lazy C++20 coroutines; ordinary
  `yield` expressions support broader expression positions and `.send(value)`,
  and async generators support lazy `__anext__`/`asend` iteration. Remaining
  protocol and placement narrowings are listed in section 8.17.
- **Standard library shims**: a growing set of commonly-needed stdlib
  modules are implemented as native shims (not requiring CPython's actual
  stdlib source on disk) - `math` (a libm-backed shim with results checked
  against CPython for its documented API), `sys`, `enum`, `abc`, `dataclasses`,
  `functools`, `itertools`,
  `contextlib`, `collections` (`deque`, `defaultdict`, `Counter`,
  `OrderedDict`, and real `namedtuple` support), `re` (a `std::regex`-backed
  subset - named groups, backreferences, lookahead, common flags), `json`
  (a recursive-descent parser for
  `loads`/`load`, plus `dumps`/`dump`), `asyncio` (real coroutine-based
  concurrency via native C++20 coroutines and an event loop - genuine
  overlapped execution, not a synchronous-equivalent simulation - see
  section 8.16) - see section 10 for each stdlib module's write-up and
  disclosed narrowings.
- **f-strings**: `f"...{expr}..."`, including format specs, conversion
  flags, and the self-documenting `{expr=}` debug specifier.
- **Containers**: `list`, `tuple`, `dict`, `set` literals and a substantial
  set of their real-world methods (`.append`, `.pop`, `.sort(reverse=)`,
  `sorted(..., reverse=)`, `.keys`/`.values`/`.items`, `.add`,
  `.union`/`.intersection`/`.difference`, slicing, slice assignment, etc.
  — see `examples/containers.py` and `examples/dict_set_stress.py`).
  `dict` and `set` are backed by a **real open-addressing hash table**
  (O(1) average insert/lookup/delete, not a linear scan), with correct
  Python dict-literal "last value wins" semantics for duplicate keys and a
  `TypeError` for unhashable keys, exactly like CPython.
- **Comprehensions**: list/dict/set comprehensions and generator
  expressions, including multiple `for` clauses, multiple chained `if`
  filters, nested-unpack `for` targets, arbitrary nesting, and isolated
  list/dict/set-comprehension target scopes (with walruses still binding to
  their containing function/module scope).
- **Unpacking**: plain, nested, and starred tuple/list unpacking
  (`a, *b, c = [...]`), in assignment, `for`-loop targets, and
  comprehension `for`-clause targets, with full CPython-exact length
  validation and error messages.
- **Built-ins**: `len`, `abs`, `min`/`max`, `sum`, `sorted`, `range`,
  `input`, the type constructors, plus `any`, `all`, `enumerate`, `zip`,
  `reversed`, `round`, `divmod`, `pow`, `chr`, `ord`, `repr`, `bin`, `hex`,
  `oct`, `hash`, `map`, `filter`, `iter`, `next`, `callable`.
- **`class` (OOP)**: real C3-linearized multiple-inheritance classes
  with `__init__`/`__new__`, instance attributes (`self.x = ...`),
  class-level shared attributes, methods, `@staticmethod` /
  `@classmethod` / `@property` (getters and setters, plus the general
  descriptor protocol), `@dataclass`, `super().method(...)`
  (cooperative, full-MRO dispatch - supports diamonds), bound methods as
  first-class values, `__str__`/`__repr__` operator hooks for
  `print()`/`str()`/`repr()`, and a full operator-overloading dunder
  protocol (`__eq__`, `__hash__`, `__bool__`, `__len__`, arithmetic +
  reflected dunders, `__matmul__`/`@`, rich comparisons, `__iter__`/
  `__next__`, `__getitem__`/`__setitem__`, `__contains__`, `__call__`).
  See section 8.11/8.11.1 for the full, disclosed list of narrowings vs.
  CPython (no real `metaclass=` invocation hook, `@classmethod`'s `cls`
  is a plain string not a real class object, a few uncommon iterator edge
  cases remain narrower than CPython, subclassing a built-in type like `list`/`dict` is rejected with an
  explicit diagnostic naming the real reason rather than silently
  accepted). A real `NotImplemented` singleton with genuine two-way
  binary-operator dispatch IS now implemented - see section 11's
  changelog. **`__slots__` is now a real, enforced storage restriction**
  (not just a parsed no-op) - see section 11's changelog for the exact
  semantics implemented (attribute-set/get/del restriction with
  CPython-matching `AttributeError` wording, MRO-wide "any un-slotted
  ancestor grants `__dict__` to the whole subtree" rule, single-string
  vs. tuple/list/set form, and real, live-aliased `obj.__dict__`/
  `hasattr(obj, '__dict__')` support for non-slotted classes).
- **`with` statement**: single and multi-item context managers via
  `__enter__`/`__exit__`, correct exception propagation/suppression. See
  section 8.13.
- **`match` statement**: substantial structural-pattern support—literal
  (including oversized BigInt), capture, wildcard, sequence (with `*rest`),
  mapping (with `**rest`), class, `or` (`|`), `as`, and guards (`if`).
  See section 8.14 for supported pattern shapes and narrowings.
- **`import`**: `import X [as Y]` and `from X import a, b as c, ... | *`
  for flat, single-file modules - resolved and fully inlined at
  *transpile* time (the entry file's own directory, then `-I` dirs, then
  a discovered `python3`/`python` installation's own module search path).
  The generated program has no Python module-loading step for these imports.
  See section 8.12 for the full writeup and disclosed
  narrowings (no package/dotted imports, eager lowering of PEP 810 lazy
  imports, no automatic per-module namespacing).
- **`input()`**: reads a line from stdin and returns `str`; wrap it in
  `int(...)` or `float(...)` when conversion is needed. The documented
  prompt and line-reading behavior is covered by the CPython differential
  fixtures.
- **`print()`**: supports `sep=`, `end=`, multiple positional arguments,
  and `str()`-style formatting for runtime values. These call forms are
  covered by CPython differential tests; see the feature-specific notes for
  any formatting limitations.

The parser's syntax baseline tracks the latest stable CPython release, but
that does not imply complete support for every construct in that release.
On 2026-11-06, [Python.org listed CPython 3.15.2](https://www.python.org/downloads/release/python-3152/)
as latest stable; the 3.16 line was still prerelease. (December 2026 is in
the future relative to this verification date, so re-check the release page
when that date arrives.) The differential runner accepts
`PYTHON=/path/to/python` so the reference parser/runtime can be selected
explicitly. The previous full `tests/run_tests.sh` attempt reached the tool
timeout without a final tally, so there is no completed full-suite result.
For the current comprehension-scope change, a focused batch of nine runtime
fixtures passed byte-for-byte against pinned CPython 3.15.2, and
`tests/run_python315_syntax_tests.sh` passed, including the new global/nonlocal
shadowing cases. The focused assignment-order regression covers RHS-first
stores, receiver/index/bound sequencing, chained and nested subscript/slice
targets, parenthesized single slice targets, for/comprehension targets,
target-local lambda defaults and async awaits, augmented
attribute/subscript/name cases, and deletion order.
`make test-python315-grammar PYTHON=/path/to/python3.15` passed its syntax and
compile-time restriction checks plus **11/11** exact-output differentials;
the Unicode/source-encoding helper tests also passed. The separate `sys.exit()`
boundary suite passed all 23 comparisons, and native ctypes tests passed. The
PEP 798/810 fixtures matched CPython 3.15.2, and the grammar target checks PEP
810's compile-time restrictions. Pre-3.15 interpreters visibly skip fixtures named
`python315_*`. The focused `examples/known_limitations/` directory
demonstrates documented gaps and is intentionally excluded from the normal
pass/fail loop. None of these results implies full CPython runtime or
standard-library compatibility. Section 8 documents the supported
constructs with examples.

## 3. How it works (pipeline)

1. **Lexer** (`src/compiler/lexer.cpp`) — Python-style, indentation-aware tokenizer.
2. **Parser** (`src/compiler/parser.cpp`) — recursive-descent, builds a full statement
   tree for the entire supported grammar.
3. **Codegen** (`src/compiler/codegen.cpp`) — the core of the engine:
   - A whole-program type-inference pass (`inferAll`/`inferTypesFixedPoint`)
     determines which values can safely use native `float`/`bool` storage.
     General Python `int` values use `pyrt::Val` so they can promote to BigInt.
   - Proven native `float`/`bool` expressions can be emitted as raw C++
     `double`/`bool`, without value-tag dispatch. Integer expressions
     normally use `pyrt::Val` operations with checked int64-sized cases and
     BigInt promotion. A separate guarded int64 specialization is available
     for restricted, proven-safe integer bodies; out-of-range inputs or
     arithmetic overflow fall back to the generic `Val` path.
   - Anything whose type can vary at runtime (the common case for function
     *parameters*, since the same function can be called with different
     argument types at different call sites, exactly like real Python) is
     represented as `pyrt::Val`, a tagged-union runtime value type (see
     `runtime/pyrt.hpp`) that provides dynamic dispatch for supported
     operations such as `+`, `==`, and `str()`. This preserves runtime
     polymorphism where implemented, within the documented Python profile
     and its known limitations.
   - **Whole-program call-site specialization (the "fast path")**: for
     eligible top-level functions, the compiler looks at every direct call
     site. When all qualifying calls are positional, exact-arity, and agree
     on supported fast-path kinds, and the function has one supported return
     kind on every path, it emits a second overload and rewires matching
     call sites to it. `float`/`bool` parameters and returns use native
     `double`/`bool`; Python `int` parameters, locals, and returns remain
     boxed as `pyrt::Val` in this ordinary `_fast` overload, and checked
     helpers preserve BigInt promotion. Separately, a restricted guarded
     `_i64` body may use raw int64 locals when the body is proven safe; large
     inputs or checked overflow fall back to the generic function. The
     recognized ctypes `c_int` accumulation shape also bounds the worst-case
     sum before native calls. Calls using keyword, default, spread, or
     mismatched argument shapes/kinds stay on the generic overload and are
     excluded from narrow fast-path return-kind inference.
     The analysis supports direct/mutual-recursive kind propagation where
     the types qualify; the generic `pyrt::Val` function is retained as the
     fallback. A `def` that's
     only ever a
     *direct* top-level statement (not nested inside an `if`/`for`/`while`
     block) is eligible for this free-function + fast-path treatment; a
     `def` nested inside a block, inside another function, or hoisted from
     a `lambda`, is instead captured as a `std::function` closure value.
4. The selected C++23 compiler builds the generated program. GCC's usual
   portable/native profiles are `-O2 -flto` and
   `-O3 -march=native -flto -funroll-loops`; Linux host-native GCC/Clang
   builds also use `-fno-plt` to avoid PLT stubs on imported calls. Clang's
   native profile uses `-O3 -march=native -flto -funroll-loops`; Clang-CL uses
   Clang's `-O3`/host-CPU options. MSVC uses `/O2 /GL /Gy /Gw` with
   `/LTCG /OPT:REF` at link time. Cross-Windows builds omit the ELF-only
   flag. The native `-march=native` profile is specific to the build
   machine's CPU and should not be distributed as a portable binary. See
   section 5 for compiler discovery and section 6 for the exact CLI.

## 4. Measured performance

`examples/fastpath.py` is a correctness demo for call-site specialization.
`benchmark/bench.py` combines recursive `fib` through n=31 with a prime
count below 2,000,000. Python integer parameters, locals, and results remain
boxed as `pyrt::Val`; checked small-int operations preserve BigInt promotion.
Fused Val predicates avoid materializing intermediate integers in hot tests;
constant `+=` and fast-range assignments reuse a boxed `K::Int` payload
where safe, with exact BigInt/generic fallback. Float/bool values can also
use native C++ storage.

A five-run sample on 2026-11-06 (GCC 14.2.0, CPython 3.15.2) produced
byte-identical stdout and stderr for all three builds in every paired run:

| Build | Median wall time (range) | Relative speed vs CPython |
|---|---:|---:|
| CPython 3.15.2 | 6.896 s (6.844–6.992 s) | 1.00x |
| Generated C++ `-O3 -march=native -flto -funroll-loops` | 0.891 s (0.858–0.909 s) | 7.74x |
| Generated C++ with those flags + workload-trained GCC PGO | 0.807 s (0.784–0.836 s) | 8.55x |

The PGO profile was trained on this exact benchmark; its result is
workload-specific. These sandbox timings are not general guarantees. See
`benchmark/README.md` for reproducible PGO commands and remeasure on the
target machine/compiler before extrapolating to other programs.

Performance remains an explicit goal alongside correctness. The runtime
uses checked-arithmetic fast cases with portable bounds-check fallbacks.
Remeasure after future runtime or code-generation changes rather than
assuming there is no speed regression.

## 5. Building

### Linux / macOS

```sh
make native                     # maximum local-speed build/pytocppiler
make portable                   # architecture-neutral build/pytocppiler-portable
./build/pytocppiler --help
make test                       # differential suite (default reference: python3)
make test PYTHON=/path/to/python3.15
make test-python315-grammar PYTHON=/path/to/python3.15
```

The default `native` profile uses `-O3 -march=native -mtune=native -flto
-funroll-loops` (GCC and Clang). It is tuned for the build machine and may
not run on older/different CPUs. `make portable` instead uses `-O2 -flto`
and emits a separate architecture-neutral executable; it requires a working
LTO linker plugin, or can be overridden with `make portable PORTABLE_OPT=-O2`.
The Makefile selects GCC first, then Clang. Set `CXX=/path/to/compiler`
(or pass `make CXX=/path/to/compiler`) to choose one explicitly. A C++23-capable
compiler and standard library are required. The Makefile supports GCC/Clang;
use the Windows build script for MSVC.

### Windows

```bat
build.bat                          rem maximum local-speed build
build\pytocppiler.exe --help
build.bat --portable               rem architecture-neutral optimized build
```

`build.bat` honors `CXX`, then searches GCC/MinGW, Clang, Clang-CL, and
MSVC, in that order. If none is found it prompts for a compiler path.
MSVC should be run from a Visual Studio Developer Command Prompt so its
headers and linker are initialized. GCC/Clang builds use `-std=c++23`;
MSVC/Clang-CL builds request `/std:c++latest`. The default local-speed
profile uses GCC `-O3 -march=native -mtune=native -flto -funroll-loops`,
Clang's `-O3` host-CPU profile, and MSVC `/O2 /GL` with `/LTCG` at link time. Clang-CL uses Clang's native CPU tuning. `--portable` avoids
machine-specific CPU flags. MinGW's GCC build links `libstdc++exp` for its
`std::print`/`std::println` implementation. These are aggressive, semantics-
preserving defaults—not every compiler switch: `-Ofast`/fast-math can change
floating-point behavior, and forcing every unroll/vectorization switch can
make a program slower or larger. `/O2` is MSVC's speed-optimization level;
MSVC has no `/O3` equivalent. For workload-specific maximums, benchmark a
representative workload and use profile-guided optimization (PGO).

The optional quick build uses `-O0` to shorten compile time while editing
the compiler itself:

```sh
make quick                       # Linux/macOS: build/pytocppiler
```

```bat
quickbuild.bat                   rem Windows: build\pytocppiler.exe
```

It produces a slower PyToCp-Piler executable than the normal optimized
build; it does not change the generated program's requested optimization
profile. The compile/runtime trade-off depends on the machine, compiler,
and workload, so this guide makes no fixed timing-ratio claim. Use the
normal native build for local speed and benchmarks, or the portable profile
when sharing the compiler executable across machines.

### Compiler discovery for generated programs

When `pytocppiler build` or `pytocppiler run` compiles generated C++, it
honors a usable `CXX` environment override first. Otherwise it searches
GCC, then Clang, then MSVC on Windows. It checks the compiler family's
version output and issues the appropriate C++23 command-line options; if
the selected toolchain lacks a required C++23 library feature, the actual
compile reports that failure. If no compiler is found, an interactive
terminal is prompted for an executable path. In non-interactive use, the
program prints an actionable error instead of blocking.

For Linux/macOS Windows-target builds, the compiler must target Windows
(for example, MinGW-w64 GCC or a Windows-targeting Clang). MSVC is not a
Linux/macOS cross-compiler. On Windows, `--windows` uses the selected
Windows-hosted compiler. See section 6.1 for target details.

The CLI path prompt is for compiling generated programs; it does not make
the Makefile itself interactive. Set `CXX` explicitly when building the
transpiler through `make`.

## 6. Usage

The CLI (`src/cli/main.cpp`) has five subcommands plus a no-subcommand
file shorthand. **Input files must use the `.py` extension.** `.mx` and
`.max` are rejected because they are reserved for the future Max language;
other non-`.py` files are also rejected.

```
pytocppiler check <file.py>             lex + parse + codegen validation; writes nothing
pytocppiler transpile <file.py> [-o out.cpp]
                                        emit C++ only; default is <stem>.generated.cpp
pytocppiler build <file.py>             transpile + compile; does NOT run
pytocppiler run <file.py>               transpile + compile one binary and run it
pytocppiler inspect <file.py>           structural summary; writes nothing
pytocppiler <file.py>                   shorthand for `pytocppiler run`
pytocppiler <file.py> -o <out.cpp>      legacy transpile-only shorthand
```

Global flags (combine with any subcommand above, in any position):

```
-Idir / -I dir      extra directory to search for `import X` modules
                     (repeatable; see section 8.12)
--verbose            print stage timings, resolved search paths, and exact
                     compiler commands
--debug              use debug symbols and low optimization for build/run
--release            for build, create only the fastest local profile; a
                     no-op alias for run, which already creates one binary
--windows            target Windows x64 for build/run; see section 6.1
--standalone         embed runtime/pyrt.hpp in generated C++ output
--version            print version/build information
-h / --help          print the usage message
```

`CXX` can explicitly select the compiler for generated programs. Without
it, discovery tries GCC, Clang, and then MSVC on Windows; if none is found,
the CLI prompts for a compiler path on an interactive terminal. For a
non-interactive invocation, it prints an error explaining how to proceed.
The compiler must support the C++23 facilities used by this project.

For non-standalone output, runtime-header discovery honors
`PYTOCPILER_RUNTIME_PATH` first; `MAX_RUNTIME_PATH` remains a legacy alias.
The compiler also searches the baked-in and executable-relative runtime
locations. `--standalone` embeds the runtime and does not require this path.

`--debug` and `--release` are mutually exclusive. They only affect `build`
and `run`; other subcommands issue a note and ignore them. `-o` is accepted
with `transpile` or the legacy no-subcommand form and is an error with the
other subcommands. On GCC/Clang, local debug builds request sanitizers;
MSVC uses its debug-symbol/low-optimization options, and a non-Windows-host
Windows cross-build uses `-g -O0` without sanitizers. `--windows --debug`
is permitted, but the cross-build does not enable the host sanitizer
runtimes.

Subcommands are recognized only when the first positional argument is the
exact keyword. Python inputs still need a `.py` suffix; a path such as
`./build.py` is treated as a file rather than the `build` subcommand.

### 6.1 Windows x64 target builds (`--windows`)

`pytocppiler build --windows <file.py>` and
`pytocppiler run --windows <file.py>` compile the generated C++ for Windows
x64. On Linux/macOS this is a cross-compile, using a Windows-targeting
MinGW-w64 GCC or Clang toolchain; on Windows it uses the selected native
Windows compiler. The generated source and runtime are intended to remain
portable C++23 rather than rely on a separate Python implementation for
Windows.

For non-Windows hosts, GCC/Clang cross-builds add static-link and strip
flags so the resulting PE32+ executable does not depend on MinGW runtime
DLLs. The `-march=native` profile still describes the build host's CPU and
is therefore not a portable profile to redistribute. The ordinary
portable profile is the safer choice for sharing with machines that may
have different CPUs.

A cross-compiled `.exe` cannot run directly on Linux/macOS. When Wine is
available, `pytocppiler run --windows` uses a dedicated prefix under
`$HOME/.cache/pytocppiler-wine-prefix` and streams the program's output.
Without Wine, it reports that the executable was built but not run.

`tests/run_tests_windows.sh` is the separate MinGW-w64-plus-Wine
differential suite. It iterates over `.py` fixtures, cross-compiles each
one, runs the result under Wine, normalizes Windows CRLF console endings,
and compares output against CPython. It requires
`x86_64-w64-mingw32-g++` and Wine. Historical counts in older changelog
entries below refer to earlier source snapshots; rerun the suite before
claiming a result for the current checkout. The compiler/runtime/rebrand
changes in this checkout have not been verified on literal Windows
hardware here.

### 6.2 Windows-target test environment notes

The Windows regression script warms a Wine prefix before its test loop to
reduce known first-launch noise in environments where a newly created
prefix can fail intermittently. That workaround is for the test
environment, not a PyToCp-Piler language limitation. The test script clearly
skips if MinGW-w64 or Wine is absent; a skipped suite is not a pass.

## 7. Repository layout

- `src/compiler/` — lexer, parser, and C++ code generator.
- `src/cli/main.cpp` — command-line application and compile/run orchestration.
- `include/pytocppiler/` — shared compiler headers.
- `runtime/pyrt.hpp` — the single-header runtime used by generated programs
  (dynamic `Val`, Python-style operations, and container support).
- `examples/` — Python source fixtures and demonstrations; see
  `examples/README.md` for a feature-oriented index. The dedicated runners
  iterate over root-level `.py` fixtures; `examples/known_limitations/`
  contains focused cases handled separately.
- `tests/` — CPython differential, exit-boundary, Python 3.15 grammar, and
  Windows/MinGW-w64-plus-Wine suites; see `tests/README.md`.
- `benchmark/` — performance-comparison harness; results depend on the
  machine, compiler, flags, and CPython version.
- `docs/` — GitHub Pages landing site and static visual assets.
- `CONTRIBUTING.md` — development and regression-test workflow.
- `Makefile` / `build.bat` — build PyToCp-Piler itself.
- `DOCUMENTATION.md` — this overview, implemented feature reference, and
  gap tracker.

---

## 8. Implemented feature reference

Every construct documented here as "supported" is covered by at least one
file in `examples/` and is verified, byte-for-byte, against the CPython
interpreter selected for `tests/run_tests.sh` (the current primary oracle is
3.15.2; some diagnostics and warnings are version-specific). If a construct
isn't listed here, assume it isn't supported — the transpiler will reject it
at compile time with a `file:line:column` error rather than silently
miscompiling it.

### 8.1 Literals & basic types

```python
x = 42            # int (arbitrary precision; small values are int64-backed,
                   # with transparent BigInt promotion when needed)
y = 3.14           # float (C++ double; native storage when proven safe)
s = "hello"        # str
flag = True        # bool
nothing = None     # None

hex_lit = 0xFF      # hex literal
oct_lit = 0o17       # octal literal
bin_lit = 0b1010     # binary literal
big = 1_000_000      # `_` digit separators work in any base
```

A variable's *kind* can change across branches, exactly like CPython:

```python
x = 1
if cond:
    x = "now a string"
print(x)
```

This is handled correctly while the transpiler uses native `double`/`bool`
storage only where type analysis can prove it safe. Python `int` stays in
`pyrt::Val` so it can grow beyond int64; its common small-value operations
still use checked int64-sized cases before promoting to BigInt. See section
3 for the current fast-path boundary.

### 8.1.1 Source encoding and Unicode identifiers

File-backed Python sources are decoded before tokenization. The implemented
PEP 263 profile recognizes cookies on the first line or, when the first line
is blank/comment-only, the second line; it supports UTF-8 with or without a
UTF-8 BOM, ASCII, ISO-8859-1/Latin-1, and Windows-1252. A BOM/cookie conflict,
invalid bytes in the declared codec, and NUL source bytes are diagnosed.
Other codecs supported by CPython's codec registry (including UTF-16/32 and
many legacy encodings) are explicitly outside this decoder profile and are
rejected rather than misread as UTF-8. The `check`, `inspect`, main-file, and
imported-module paths share this decoding step.

Identifiers are tokenized using generated Unicode 17.0.0 XID tables, then
normalized to NFKC after raw-spelling hard-keyword classification. Columns
advance by Unicode code point. The differential fixtures cover normalization,
soft-keyword spellings, Unicode names in several contexts, and the supported
source-encoding subset (`examples/python315_unicode_identifiers.py` and
`examples/python315_source_encoding_*.py`). This targeted coverage does not
verify every Unicode identifier-bearing grammar context or the full PEP 263
codec set; see `docs/PYTHON_3_15_2_GRAMMAR_COVERAGE.md` for the current audit.

### 8.2 Operators

| Category     | Operators                                   | Notes |
|--------------|----------------------------------------------|-------|
| Arithmetic   | `+ - * / // % **`                             | `/` always produces `float`; `//` floors (matches Python, not C++ truncation); `%` follows the sign of the divisor. Each also dispatches to a class instance's matching dunder (`__add__`/`__radd__`, etc. - see section 8.11.1) when an operand is one. |
| Matrix mult. | `@`                                             | Dunder-dispatch-only (`__matmul__`/`__rmatmul__`, section 8.11.1) - there's no built-in matrix/array type, so `@` between two plain numbers always raises `TypeError`, exactly like real Python. |
| Comparison   | `== != < <= > >=`, chained (`0 < x < 10`)      | Chained comparisons short-circuit like Python's. Each also dispatches to a class instance's matching dunder (`__eq__`, `__lt__`, etc. - section 8.11.1) when an operand is one. |
| Boolean      | `and` `or` `not`                               | Short-circuiting; `and`/`or` return one of their operands (not coerced to `bool`), matching Python. |
| Identity     | `is` / `is not`                                | Reference/identity semantics for containers; value semantics for `int`/`float`/`bool`/`None`/short strings, matching CPython's observable behavior for the supported type set. |
| Membership   | `in` / `not in`                                | Works on `str`, `list`, `tuple`, `dict` (checks keys), `set`, and any class instance defining `__contains__` (or, failing that, `__iter__`/`__next__` - section 8.11.1). |
| Bitwise      | `& \| ^ ~ << >>`                               | Require `int`/`bool` operands (a `float` operand raises `TypeError`, matching CPython exactly); `<<`/`>>` by a negative count raises `ValueError: negative shift count`. `&`/`\|`/`^` return `bool` when both operands are `bool` (`True & False` is `False`), otherwise `int`; `<<`/`>>` always return `int`. `int` is real arbitrary-precision bignum (see section 2 and 11.1) - `1 << 100`, `2**200`, etc. all produce the exact, CPython-matching value rather than overflowing or wrapping. |
| Augmented    | `+= -= *= /= //= %= **= &= \|= ^= <<= >>= @=`  | |

### 8.3 Control flow

```python
if a < b:
    ...
elif a == b:
    ...
else:
    ...

while cond:
    ...
    if done:
        break
    continue

for i in range(10):          # range-specialized BigInt loop (no int64 limit)
    ...
for i in range(2, 10, 2):    # start/stop/step, all forms supported
    ...
for item in some_list:       # also: tuple, dict (iterates keys), set, str
    ...
for k, v in some_dict.items():
    ...
```

`break`/`continue` work in both `for` and `while`, including nested loops
(they apply to the innermost enclosing loop, like Python).

A `for ... in range(...)` loop's variable retains its *last successfully
iterated* value after the loop ends normally — not a "one past the end"
value — exactly matching CPython (e.g. `for i in range(5): pass` followed
by `print(i)` prints `4`, not `5`). See `examples/loops.py`.

Both loop forms also support the `else` clause: the `else` block runs if
(and only if) the loop completed without hitting a `break` - exactly like
CPython:
```python
for n in candidates:
    if is_prime(n):
        break
else:
    print("no prime found")   # runs only when the loop never broke
```
This has zero overhead for the (overwhelming majority of) loops that don't
use `else` - the "did it break?" tracking flag is only generated for loops
that actually have one.

`assert` and `del` are also supported:
```python
assert x > 0
assert isinstance_like_check, "custom failure message"   # any expression, str()'d like CPython
del my_list[2]        # item deletion
del my_dict["key"]    # KeyError if missing, matching CPython
del my_list[1:3]      # slice deletion
```
Deleting a plain variable name (`del x`) is supported for tracked ordinary
function locals and statically-known module globals (including a module name
rebound through a `global x` declaration). Local deletion clears the
`__ub_<name>` flag, so a read after `del x` - or a second `del x` - raises
`UnboundLocalError`; module deletion clears the module binding flag, so the
corresponding later read raises `NameError`. Re-assignment marks the binding
present again. Deleting a parameter/`*args`/`**kwargs`, a `nonlocal` name, a
function-local nested `def` name, or a plain direct top-level function name
is still rejected with a compile-time diagnostic rather than silently
miscompiled. Item/slice deletion remains supported. See `examples/del_name.py`
and `examples/module_global_binding.py` for differential-tested cases.

Chained assignment is supported for any mix of simple/subscript/slice
targets:
```python
a = b = c = 0
grid[0][0] = grid[1][1] = 9
```
(Combining chained assignment with tuple/list-unpacking on a non-final
target, e.g. `a = b, c = 1, 2`, is a rare combination that isn't supported
yet - a clear error is raised rather than silently mishandling it.)

Ternary conditional expressions are supported, including chaining:
```python
label = "big" if x > 3 else "small"
sign = "pos" if n > 0 else "neg" if n < 0 else "zero"
```
Only the taken branch's side effects run (matches Python's short-circuit
evaluation, not an eager evaluate-both-then-pick).

The walrus / assignment-expression operator is also supported anywhere an
expression is allowed:
```python
if (n := compute()) > 0:
    print(n)
while (line := next_line()):
    process(line)
a = (b := 5) + (c := 10)   # chains fine: a=15, b=5, c=10
```

`try`/`except`/`else`/`finally` and `raise` are supported:
```python
try:
    x = 1 / 0
except ZeroDivisionError as e:
    print("caught:", e)
except (ValueError, TypeError) as e:
    print("one of two types:", type(e), str(e))
except:
    print("bare except - catches anything")
else:
    print("runs only if the try body raised nothing")
finally:
    print("always runs, exactly once, on every exit path")

def risky(n):
    if n < 0:
        raise ValueError("negative")
    return n

try:
    risky(-1)
except ValueError:
    raise   # bare `raise` re-raises the currently-caught exception

raise RuntimeError("custom tag")   # any capitalized name works as a
                                    # lightweight exception "tag" without
                                    # needing a prior definition at all;
                                    # raising `MyCustomError("x")` with no
                                    # prior definition is fine and
                                    # catchable by that same name
```
Exception matching, multi-type `except (A, B):` tuples, `as name:` binding,
bare `except:`, `try/else`, `finally` (guaranteed to run exactly once on
every exit path - normal completion, `return`, `break`/`continue`, or an
in-flight exception, via a single RAII guard under the hood, not duplicated
code), and bare `raise` (re-raise) all match CPython semantics exactly.
`isinstance(e, SomeBuiltinType)` and `type(e)` work on a caught exception
value (see section 8.10).

Narrowings (documented, not silent):
- A "custom exception type" is just a bare capitalized name used as a tag
  with `raise Name("msg")` / `raise Name` / `except Name:` - it isn't a
  real type object, has no inheritance beyond the five built-in exception
  bases this engine recognizes (`ValueError`, `TypeError`, `KeyError`,
  `IndexError`, `ZeroDivisionError`, `RuntimeError`, `StopIteration`,
  `Exception`, ... all catchable by `except Exception:`), and can't carry
  extra attributes. This is still true even now that a real `class`
  statement exists (see section 8.11) - `class MyError(Exception): ...`
  works fine as an ordinary class, but `raise`/`except` don't yet look at
  real class identity/inheritance at all, only at this separate bare-name
  tag mechanism - the two features aren't unified yet.
- `raise Expr(msg)` supports at most one positional constructor argument
  (the message); `raise Expr(a, b)` or any keyword argument is a clear
  compile-time error, not a silent truncation.
- `raise Expr from Expr2` (explicit exception chaining, PEP 3134) is fully
  modeled, not just parsed: `e.__cause__` is set to the real, caught `Expr2`
  exception value (walkable through multiple levels -
  `e.__cause__.__cause__`, etc. - if `Expr2` itself had its own cause),
  and `from None` explicitly sets `__cause__` to `None` too (this engine
  doesn't print real tracebacks at all - see below - so the display-
  suppression half of `from None`'s real behavior has no observable effect
  either way; only `__cause__`/`__suppress_context__` introspection would
  differ, a disclosed narrowing).

  ~~Not modeled: *implicit* chaining.~~ **FIXED** — CPython's *implicit*
  exception chaining (PEP 3134's other half, distinct from the explicit
  `from` clause above) is now fully modeled too: raising a NEW exception
  while another is already being handled (i.e. from inside a matched
  `except`/`except*` clause's body, at any nesting depth, including from
  an internal runtime error like a `KeyError` from `d[missing]` rather
  than just an explicit `raise`) automatically sets the new exception's
  `__context__` to that already-being-handled exception - with no
  explicit `from` needed, e.g.:
  ```python
  try:
      raise ValueError("inner")
  except ValueError:
      raise RuntimeError("outer")   # outer.__context__ is the ValueError
  ```
  Implementation: `PyException` carries a new `context` field (a
  `shared_ptr`, independent of the existing explicit `cause` field - a
  `raise X from Y` sets BOTH, exactly like real CPython); a thread-local
  `pyrt::handledExceptionStack()` tracks "currently being handled"
  exceptions; generated code for each matched `except`/`except*` clause
  constructs a `pyrt::HandledExceptionGuard` (RAII push/pop) for the
  clause body's duration; every one of this engine's "root" exception-
  construction points (`pyError`, `pyRaise`, and the new `throwExc`
  wrapper around `makeRaisedExc`/`valToRaisedExc`, covering both
  internal runtime errors and every user `raise`) calls
  `attachImplicitContext` right before throwing, which reads the top of
  that stack. `__context__` is exposed to Python-level code the same way
  `__cause__` already was - through `excToVal`, which now recursively
  copies both chains into the Val's `dict` - so `e.__context__`,
  `e.__context__.__context__`, etc. are all walkable. A bare re-raise
  (`raise` with no expression) compiles to a plain C++ `throw;` of the
  SAME exception object, so its `__context__`/`__cause__` are naturally
  unchanged, matching CPython; a re-raise BY NAME (`raise e` for a
  previously-bound `e`, no explicit `from`) similarly preserves `e`'s own
  pre-existing `__cause__` (via the new `valOwnCause` helper) rather than
  dropping it, and unconditionally preserves `e`'s own `__context__` too
  (there being no syntax to override it on a re-raise). Verified against
  real CPython 3.13 across 10 scenarios (see
  `examples/implicit_exception_context.py`): basic implicit chaining;
  internal-runtime-error chaining; no spurious context outside any
  `except`; coexistence with an explicit `from`; cause preservation
  across re-raise-by-name; multi-level context chains
  (`__context__.__context__`); bare re-raise inside a nested handler;
  context correctly reset once an earlier `except` block has exited;
  chaining from inside a loop body; and a bare `except:` clause. All 10
  match CPython exactly, and this remains in the main differential suite
  (`tests/run_tests.sh`; the selected interpreter version and current suite
  totals are reported by each run).
- An **uncaught** exception at the top level still terminates the process
  with exit code 1 and prints just `Type: message` to stderr - not
  CPython's multi-line `Traceback (most recent call last): ...` framing
  (see section 9 for the full rationale).

~~Not supported: exception groups (`except*`).~~ **FIXED** — `except*
Type as name:` (PEP 654) is supported: each `except*` clause binds
`name` to a real `ExceptionGroup`/`BaseExceptionGroup` instance (with
working `.message`/`.exceptions`) wrapping the matching exception,
exactly like real CPython, and clause selection by caught type matches
CPython's own matching rules. Verified byte-for-byte against CPython via
the permanent regression test `examples/exception_groups.py` (multiple
`except*` clauses, `.message`/`.exceptions` introspection, iterating the
wrapped exceptions, and falling through to an unmatched later statement).
Disclosed narrowing: real CPython's full "split" semantics — a single
`raise`d `ExceptionGroup` that actually contains SEVERAL differently-
typed sub-exceptions being partially matched and re-split across
multiple `except*` clauses, with any genuinely-unmatched remainder
re-raised — is not modeled; this engine's `except*` always wraps exactly
the ONE exception that was raised/propagating into a single-element
group and dispatches it to the first matching clause, which is already
byte-for-byte correct for the overwhelmingly common case (a single
`try` block raising one real exception caught by one `except*` clause)
but diverges for a program that deliberately constructs and raises a
pre-built multi-exception `ExceptionGroup`/`BaseExceptionGroup` itself.
~~`match`/`case` structural pattern matching~~ and ~~`with`/context
managers~~ are now both supported — see section 8.13 (`with`) and
section 8.14 (`match`). (This paragraph previously, incorrectly, listed
both as unsupported after they were implemented in a later work
session; fixed here to match reality.)

### 8.4 Functions

```python
def add(a, b):
    return a + b

def greet(name, greeting="Hello"):   # default evaluated once when def runs
    return f"{greeting}, {name}!"

def total(*args, **kwargs):
    s = 0
    for a in args:
        s += a
    return s

def outer():
    count = 0
    def inner():       # real closure: reads/writes outer's `count`
        nonlocal count
        count += 1
        return count
    return inner()
```

Supported:
- Recursion (direct and mutual).
- Nested function definitions with real closures — including a `def`
  nested inside an `if`/`for`/`while` block, not just directly inside
  another function.
- Default argument values. Each supported definition evaluates its
  defaults exactly **once, left-to-right, when the `def`/`lambda` statement
  executes**. Plain module-level functions store those values in module
  slots; closures capture the values when each closure instance is created.
  Mutable defaults remain shared between calls, matching CPython. See
  `examples/top_level_default_semantics.py` and section 8.5.
- `*args` (collected into a `tuple`), `**kwargs` (collected into a `dict`).
- Keyword arguments at call sites: `add(a=1, b=2)`, mixed positional+keyword.
- Positional-only (`def f(a, b, /, c):`) and keyword-only (`def f(a, *,
  b):`, and also `def f(a, *args, b):` - anything after a `*args`
  collector is keyword-only too) parameter markers, fully enforced at the
  call site with CPython's own errors and exact wording: too many
  positional arguments (`f() takes 2 positional arguments but 3 were
  given`, or the `takes from X to Y positional arguments` form when some
  are optional), a positional-only parameter passed by keyword (`f() got
  some positional-only arguments passed as keyword arguments: 'a, b'`), a
  parameter bound both positionally and by keyword (`f() got multiple
  values for argument 'a'`), an unrecognized keyword with no `**kwargs` to
  catch it (`f() got an unexpected keyword argument 'c'`), and missing
  required arguments batched into one message (`f() missing 2 required
  positional arguments: 'b' and 'c'`, with Oxford-comma joining for 3+
  names, and keyword-only misses reported separately/after positional
  ones, exactly matching CPython's own precedence). This replaced a
  previous, more permissive binder that **silently accepted** all of these
  invalid-call shapes (extra positional/keyword arguments were just
  dropped, a duplicate positional+keyword binding let the keyword value
  win with no error) — see section 10's changelog for the full writeup of
  that fix. A function using neither marker is completely
  unaffected in spirit (same errors fire for it too - e.g. a plain
  `def f(a, b):` already correctly rejects `f(1, 2, 3)` and `f(1, b=2,
  c=3)`), and this validation never touches the maximally-fast native
  `_fast` call overload's performance for ordinary (marker-free) functions
  called with exactly the right positional shape - only a function that
  actually uses `/`/`*` markers opts out of that native fast path (a rare
  case in practice), always using the fully-validated dynamic path instead.
- Module-level ("global") variables are visible from every function, without
  needing a `global` declaration, for both reads and mutation-via-reference:

```python
counter = [0]

def bump():
    counter[0] += 1      # no `global` needed - mutates the module global
    return counter[0]

LIMIT = 100

def under_limit(n):
    return n < LIMIT     # plain read of a module global

print(bump())            # 1
print(bump())            # 2
print(under_limit(50))   # True
```

  A function's own local of the same name still correctly shadows the
  module global, exactly like real Python.

#### `global` / `nonlocal`

```python
total = 0
def add(n):
    global total      # rebind the module-level `total`, not a fresh local
    total += n

def outer():
    count = 0
    def inner():
        nonlocal count   # rebind outer()'s `count`, through any nesting depth
        count += 1
        return count
    return inner(), inner()   # (1, 2)
```

Without `global`/`nonlocal`, assigning to a name always creates a fresh
local for that function (matching Python's default scoping) — mutating an
outer variable *through a reference* (`counter[0] += 1`, `lst.append(x)`)
never needed either keyword and already worked; these statements are only
needed to directly *rebind* the name itself. Both keep the variable fully
natively typed end-to-end where provably safe (no forced boxing penalty
just for crossing a function/closure boundary).

#### Call-site argument spreading (`*args` / `**kwargs` at the call site)

```python
def add3(a, b, c):
    return a + b + c

nums = [1, 2, 3]
print(add3(*nums))                       # 6

def greet(name, greeting="Hello"):
    return f"{greeting}, {name}!"

opts = {"greeting": "Hi"}
print(greet("World", **opts))            # Hi, World!

def forward(*args, **kwargs):
    return add3(*args)                   # the common "forwarding" pattern

print(forward(10, 20, 30))               # 60

print(add3(1, *[2, 3]))                  # mixed plain + spread args, 6
```

Each argument expression (plain, keyword, or spread) is evaluated exactly
once, left to right — matching Python's evaluation order even when a spread
expression has side effects. `**expr` must evaluate to a `dict` with string
keys (`TypeError` otherwise, matching CPython's wording). Spreading also
works when the callee is a dynamic/first-class value (a variable, a
list/dict element, a returned function) — see section 8.5.

Call-site spreading with `*`/`**` into `print()` is supported, including
`sep=` and `end=`; the fully dynamic `file=` case retains the runtime's
file-object limitation described in section 8.9. Other builtins such as
`len(*args)` remain outside the currently supported call-spread subset.
Spreading into a user-defined function (by name or through a dynamic/
first-class callee) and `obj.method(*args)` are also supported.

#### Decorators

```python
def logger(fn):
    def wrapper(*args, **kwargs):
        print("calling")
        result = fn(*args, **kwargs)
        print("done")
        return result
    return wrapper

@logger
def add(a, b):
    return a + b
print(add(2, 3))          # prints "calling" / "done" / 5

def repeat(n):             # decorator *factory* - `@repeat(3)` calls this
    def deco(fn):           # first to get the real decorator, `deco`
        def wrapper(*args, **kwargs):
            result = None
            for _ in range(n):
                result = fn(*args, **kwargs)
            return result
        return wrapper
    return deco

@repeat(3)
def greet(name):
    print("hi", name)
greet("bob")               # prints "hi bob" three times

@logger
@repeat(2)                  # stacking works, applied bottom-up exactly
def ping():                 # like CPython: `ping = logger(repeat(2)(ping))`
    return "pong"
```
A decorated `def` — at module level, nested inside another function, or
even nested inside an `if`/`for`/`while` block — always becomes a callable
*value* under the hood (never a bare maximally-fast free function), since
applying the decorator needs a real value to pass it; calling it afterwards
has the same small dynamic-dispatch overhead as calling any other
closure/first-class function value (see section 8.5) — a plain,
undecorated top-level `def` is completely unaffected and keeps its usual
zero-overhead native fast path. Decorated functions work correctly when
recursive, when mutating a `global`, when called from other top-level
functions, and when forwarding `*args`/`**kwargs`.

Narrowed: the decorator expression itself must be a bare name (`@logger`)
or a call whose callee is a bare name (`@repeat(3)`) — `@module.deco` or
any other dotted/subscripted decorator expression isn't supported (there's
no module system, and a class instance is the only thing attribute access
works on - see section 8.11). ~~Decorators on a `class` method
(`@staticmethod`/`@classmethod`/`@property`) are explicitly rejected
too~~ — this is now **out of date**: `@staticmethod`/`@classmethod`/
`@property` (and `@name.setter`) on a method ARE supported — see section
8.11's dunder-protocol/method writeup. What remains narrowed on a class
method specifically is a general user-defined decorator (`@logger` on a
method, as opposed to on a top-level function) — only the four builtin
method decorators above are recognized there.

~~Not yet supported: generators (`yield`), `async def`.~~ — out of date:
both are supported now (generators as true lazy coroutines - see section
10's "true lazy coroutines" entry and `examples/generators.py`; `async
def`/`await` as real native-coroutine concurrency - see section 8.16 and
`examples/async_await.py`).

### 8.5 `lambda` and first-class functions

```python
f = lambda x: x + 1
print(f(5))                              # 6

add = lambda a, b: a + b
g = lambda x=10: x * 2                   # defaults work, same as `def`
h = lambda *args, **kwargs: sum(args)    # *args/**kwargs work too

def make_adder(n):
    return lambda x: x + n               # closures: captures n
add5 = make_adder(5)
print(add5(10))                          # 15

fact = lambda n: 1 if n == 0 else n * fact(n - 1)   # recursion via the
print(fact(5))                                      # captured outer name - 120

funcs = [lambda x: x + 1, lambda x: x * 2]
print([fn(3) for fn in funcs])           # [4, 6] - calling through a list element

def square(x): return x * x
named = square                           # any function - not just a lambda -
print(named(5))                          # is a first-class value: 25

ops = {"add": lambda a, b: a + b}
print(ops["add"](3, 4))                  # 7 - calling through a dict element
```

Any function - a `lambda` or a plain `def` - can be assigned to a variable,
stored in a `list`/`dict`, passed as an argument, or returned from another
function. Calling through such a dynamic value (anything that isn't a
statically-known function name) dispatches through a small runtime check
that raises `TypeError: '...' object is not callable` if the value turns
out not to be a function - exactly like CPython. This dynamic-call path is
separate from, and never slows down, the normal fast path used when the
callee is a plain function name known at compile time.

Implementation note for the curious: every `lambda params: body` is hoisted
(before any scope/type analysis) into a synthetic nested `def
__lambda_N(params): return body`, so it gets closures/defaults/
`*args`/`**kwargs`/recursion (through its own enclosing variable,
late-binding, exactly like CPython) completely for free from the existing
nested-function machinery, with no new calling-convention code of its own.
A bare reference to *any* function's name in value position (`f = some_def`,
`funcs = [a, b]`, `apply(some_def)`) produces a real callable `pyrt::Val`,
and calling through a dynamic value - a variable, a list/dict element via
subscript, a parenthesized/returned expression - dispatches through a
`pyrt::callVal` runtime helper, including call-site `*args`/`**kwargs`
spreading through a dynamic callee. None of this touches, or slows down,
the existing maximally fast direct-call path for a statically-known
top-level/nested `def`.

`key=` on `sorted()`, `.sort()`, `min()`, and `max()` accepts a `lambda`,
a named function, or one of the common single-argument builtins
(`len`, `abs`, `str`, `int`, `float`, `bool`, `round`, `ord`, `chr`,
`repr`, `bin`, `hex`, `oct`, `hash`) directly as a value (decorate-sort-
undecorate, so the key function runs exactly once per element, not once
per comparison):

```python
print(sorted([3, 1, 2], key=lambda x: -x))   # [3, 2, 1]
words = ["bb", "a", "ccc"]
words.sort(key=len)                           # ['a', 'bb', 'ccc']
print(min([3, -5, 2], key=abs))               # 2
```

`map()` and `filter()` are implemented as lazy iterators, matching CPython:
constructing one obtains its input iterator(s) without advancing them, and
`next()`, `for`, or another consumer pulls only as much as it needs. `map()`
supports multiple input iterables and stops at the shortest one.

```python
print(list(map(lambda x: x * 2, [1, 2, 3])))        # [2, 4, 6]
print(list(filter(lambda x: x > 0, [-1, 2, -3])))   # [2]
print(list(filter(None, [0, 1, "", "a"])))          # [1, 'a']
```

One disclosed narrowing: a builtin with optional/multiple arguments or
special call-site parsing (`range`, `sorted` itself, `zip`, `enumerate`,
`divmod`, `pow`, ...) can still only be *called* directly - referencing it
as a bare value (e.g. `key=range`) raises a clear diagnostic rather than
guessing which arity/overload was meant.

#### The "freeze the current loop variable" idiom

```python
funcs = []
for i in range(3):
    funcs.append(lambda i=i: i * i)   # correct: works - each closure gets
print([f() for f in funcs])           # [0, 1, 4] - its own frozen i


def make_funcs():
    out = []
    for i in range(5):
        out.append(lambda i=i: i * i)
    return out

print([f() for f in make_funcs()])    # [0, 1, 4, 9, 16] - also correct


frozen = {i: (lambda i=i: i * i) for i in range(3)}   # fresh closure/default each pass
print([frozen[i]() for i in range(3)])                # [0, 1, 4]
```

`lambda i=i: ...` (or `def f(i=i): ...`) written as a plain statement
inside a `for`/`while` loop's body — at true module top level *or* nested
inside a function — is recreated fresh every iteration, with its default
evaluated exactly once at that creation point (matching CPython's real
timing), and works exactly like CPython. This is implemented by having
every nested-closure-creation site evaluate each parameter default exactly
once, at the precise moment that specific closure instance is constructed,
and freezing the result into the closure via an explicit init-capture
(`[=, __t = __t]`) instead of recomputing it fresh inside the closure body
on every call. See `examples/loop_capture.py`.

**FIXED** (previously a disclosed gap): a `lambda` written directly as the
element/value expression, a filter condition, or the iterable *inside a
comprehension or generator expression* — e.g.
`{i: (lambda i=i: i*i) for i in range(5)}` — is now recreated fresh on
every relevant pass through the comprehension, with its own defaults
evaluated at that exact moment, exactly like a `lambda` written inside a
plain `for`/`while` loop body already worked. This previously required a
moderate AST restructuring (`CompClause` gained `iterHoisted`/
`condHoisted` slots and `Expr` gained `elementHoisted`/`dictValueHoisted`
slots — each a `std::vector<Stmt>` of synthetic lambda-defs to re-run at
that exact point on every pass, requiring `struct Stmt;` to be forward-
declared ahead of `CompClause` in `include/pytocppiler/ast.hpp`, the same pattern
already used for `MatchCase::body`) plus matching updates to every scope-
building pass that walks statement lists (`collectLocalsOne`,
`collectFreeRefs`, the native-type-inference `inferAll` sweep) via a new
shared `forEachComprehensionHoisted` helper, since these hoisted defs live
inside an *expression*'s own slot rather than an ordinary statement
sibling, so the passes' usual statement-tree recursion can't find them on
its own. Verified byte-for-byte against CPython for: a plain list/dict/set
comprehension and a generator expression each with a frozen-default
lambda, a comprehension with multiple `for` clauses plus an `if` filter
that all reference the frozen variables, a lambda nested inside another
lambda inside a comprehension, a comprehension nested inside another
comprehension's element, a lambda default hidden inside the `if` filter
expression itself, the frozen-default-vs-live-closure distinction (one
parameter frozen via a default, a different outer variable read live via
an ordinary closure, matching CPython's exact split), and the whole thing
repeated one level deeper inside a real function body rather than at
module level — see `examples/comprehension_lambda_freshness.py`. One
unrelated, pre-existing, still-open narrowing surfaced while probing this
area: this engine cannot hash a function/closure value at all (`{some_lambda}`
or using a lambda as a dict key raises `TypeError: unhashable type:
'function'` even outside any comprehension), so a lambda cannot be placed
into a `set` or used as a dict key — unaffected by, and unrelated to, the
fix above.

### 8.6 Strings & f-strings

```python
name = "World"
print(f"Hello, {name}!")
print(f"{3.14159:.2f}")          # format specs supported
print(f"{value!r}")              # conversion flags supported where meaningful
print(f"{value=}")               # self-documenting debug specifier (3.8+): "value=<repr>"
print(f"{value = :.2f}")         # combines with whitespace/format-spec, verbatim like CPython
```

String methods and operations are dispatched dynamically and match CPython's
observable behavior (slicing, concatenation with `+`, `*` repetition, `in`
substring check, comparison, `len()`, etc.).

`%`-style formatting and `.format()` are both supported:
```python
"%d apples" % 5                 # '5 apples'
"%s and %s" % ("a", "b")        # 'a and b'
"%.2f" % 3.14159                # '3.14'
"%5d|" % 3                      # '    3|' - width
"%-5d|" % 3                     # '3    |' - left-justify
"{} and {}".format("x", "y")    # 'x and y'
"{0} {1} {0}".format("a", "b")  # 'a b a' - positional index, reusable
"{name} is {age}".format(name="bob", age=5)   # 'bob is 5'
"{:.2f}".format(3.14159)        # '3.14' - format spec, same mini-language as f-strings
```
Both match CPython's exact successful-case output. Error cases raise a
`TypeError`/`ValueError` too (wrong argument count, unsupported format
character), but the exact wording can differ from CPython's own message
for a type-mismatched conversion (e.g. `"%d" % "x"` raises `TypeError:
cannot convert str to int` here vs. CPython's `TypeError: %d format: a
real number is required, not str`) — a disclosed, lower-priority
wording-only gap, not a behavioral one (both exit non-zero with a
`TypeError`).

Triple-quoted strings (`'''...'''` / `"""..."""`, including the f-string
form `f"""..."""`) are supported and can span multiple source lines; a
bare triple- (or single-)quoted string used as a statement - the common
docstring position at the top of a module/function body - parses as a
harmless discarded expression statement, matching CPython's runtime
no-op behavior for it (there's no `__doc__` attribute access yet, since
that needs attribute access on function/module objects as a separate
feature):

```python
"""Module docstring - evaluated and discarded, like CPython does at runtime."""

def greet(name):
    """Docstring for a function - same no-op treatment."""
    return f"Hello, {name}!"

s = """line one
line two"""
print(s)
```

Raw strings (`r"..."`, including the raw f-string combo `rf"..."`/`fr"..."`)
are supported - backslashes are kept literally (except that a backslash
still "escapes" the closing quote character itself, matching CPython's
exact raw-string rule):
```python
path = r"C:\Users\name\file.txt"
pattern = rf"\d+_{suffix}"
```
Byte string literals (`b"..."`, `rb"..."`/`br"..."`) **are** supported -
they produce a real, distinct `bytes` object (not a disguised `str`), with
its own `repr()` and its own iteration behavior (iterates to `int`s, not
1-character strings). See section 8.15 for the full `bytes`/`bytearray`
writeup.

### 8.7 Containers

#### list
```python
xs = [1, 2, 3]
xs.append(4)
xs.pop()
xs.sort()
xs.sort(reverse=True)            # supported
print(sorted(xs))
print(sorted(xs, reverse=True))  # supported
xs[1:3]                          # slicing (read)
xs[1:3] = [9, 9, 9]               # slice assignment - splice, can change length
xs[::2] = [0, 0, 0]                # extended slice - length must match exactly
xs[:] = [1, 2, 3]                  # replace entire contents in place
```
Assigning to a slice of a `tuple` correctly raises `TypeError` (tuples are
immutable). Augmented slice assignment (`lst[a:b] += rhs`) is also
supported: the target container and bounds are evaluated once, the old
slice is read before evaluating the RHS, and the result is assigned back.
For list slices, `+=` accepts any iterable, matching `list.__iadd__`; an
extended slice still rejects a result whose length differs from the
selected slice. See `examples/aug_assign.py`.

#### tuple
```python
t = (1, 2, 3)
a, b, c = t                       # unpacking
a, (b, c) = (1, (2, 3))           # nested unpacking, any depth
for name, (math, sci) in data:    # nested unpacking in for-loop targets too
    ...

first, *middle, last = [1, 2, 3, 4, 5]   # starred-unpack target: middle == [2, 3, 4]
x, *rest = [1, 2, 3]                     # leading;  rest == [2, 3]
*rest2, y = [1, 2, 3]                    # trailing; rest2 == [1, 2]
only, *empty = [1]                       # starred target binds [] when nothing is left over
for head, *tail in [[1, 2, 3], [4, 5]]:  # for-loop targets support a star too
    ...
```
Every unpack above (plain, nested, starred, `for`-loop target) validates the
source's length up front and raises CPython's exact `ValueError` wording on
a mismatch - `too many values to unpack (expected N)` with no star, or
`not enough values to unpack (expected N, got M)` / `not enough values to
unpack (expected at least K, got N)` for too few. At most one `*target` is
allowed per comma-separated list (CPython's "multiple starred expressions
in assignment" is raised at parse time otherwise). See
`examples/starred_unpack.py`.

Parenthesized-leading targets and chained unpack targets are supported too:
`(a, b), c = ((1, 2), 3)`, `a, *b = c, d = [1, 2]`, and nested/starred
forms on any link of a chained assignment are covered by
`examples/chained_unpack_assignment.py` and `examples/starred_unpack.py`.

~~Starred expressions in a literal/return (`return 1, *rest`, `[*a, *b]`,
`(*a, *b)`, `{*a, *b}`, `{**a, **b}`) are also not yet supported — a hard
parse error.~~ — **FIXED**: all of these now work, including nested
spreads (`[*[*a, *b], "end"]`) and dict-spread "last value wins" override
semantics (`{**d1, "x": 100}`), verified byte-for-byte against CPython.
(This paragraph was left stale after a later session implemented the
feature — fixed here to match reality; see
`examples/starred_dict_unpack.py`.) This is on top of the already-supported
*call-site* spread (`f(*args)`, `f(**kwargs)`).

#### dict
```python
d = {"a": 1, "b": 2}
d["c"] = 3
d.get("missing", "default")
d.setdefault("d", 0)
d.pop("a")
d.update({"e": 5})
for k in d: ...
for k, v in d.items(): ...
d.keys(); d.values(); d.items()
d.copy(); d.clear()
```

`dict` (and `set`, below) is backed by a **real open-addressing hash table**
— average O(1) insert/lookup/delete, not a linear scan — with correct
insertion-order iteration and Python's "last value wins" semantics for
duplicate keys in a literal (`{"a": 1, "a": 2}` → `{"a": 2}`). In
CPython 3.15, a `TypeError` raised while hashing a dict key or set element
is wrapped with container context, e.g. `cannot use 'list' as a dict key
(unhashable type: 'list')` or `cannot use 'list' as a set element
(unhashable type: 'list')`; direct `hash(value)` retains the bare
`unhashable type` message. Empty-container lookups validate the key too.
These are real, catchable exceptions (see section 8.3), so
`except TypeError:` catches them like CPython.

#### set
```python
s = {1, 2, 3}
s.add(4)
s.remove(1)       # raises KeyError if missing - a real, catchable exception, same as CPython
s.discard(99)     # no error if missing
s.union(other)
s.intersection(other)
s.difference(other)
s.copy()
```

See `examples/dict_set_stress.py` for an exhaustive, CPython-verified
exercise of every one of the above (including a 50,000-entry dict and set,
to validate behavior at scale, not just on toy inputs).

### 8.8 Comprehensions

```python
[x * 2 for x in xs]                       # list comprehension
{x: x * x for x in xs}                    # dict comprehension
{x for x in xs if x > 2}                  # set comprehension
sum(x * x for x in xs)                    # generator expression (sole call argument)
list(x for x in xs)                       # generator expression, explicit parens optional here too

[x for x in range(20) if x % 3 == 0 if x % 2 == 0]   # multiple `if` filters (all must pass)
[x * y for x in range(3) for y in range(3)]           # multiple `for` clauses, left-to-right nesting
{k: v * 10 for k, v in d.items()}                      # unpacking in the `for` target
[[y for y in range(x)] for x in range(4)]              # nesting
```

A `range(...)` clause in a list/set/dict comprehension, or in a generator
expression after its first clause, uses the same specialized BigInt-counter
loop as a plain `for` statement. It avoids general-iterator dispatch while
retaining arbitrary-precision Python integer semantics. A genexp's outermost
`range(...)` source still goes through the ordinary range builtin; the
current range-memory limitation is noted below.

A generator expression (`(x for x in it)`) is a true lazy, one-shot
`generator` iterator. Python evaluates the outermost iterable and acquires
its iterator when the expression is created; later clauses, filters, lambda
definitions, and result expressions run only as the consumer requests values.
The loop targets live in the generator's implicit scope, and captured local
variables use shared cells so the generator can outlive its creating function
and still observe later rebinding. Starred PEP 798 results are expanded
incrementally as well. PEP 572's comprehension restrictions are enforced:
walrus targets cannot rebind an enclosing/current comprehension iteration
variable, and assignment expressions are rejected inside comprehension
iterable expressions. The differential coverage for timing, scope, nested
clauses, captured cells, lambdas/defaults, walrus/global/nonlocal binding, and
starred results is in `examples/generator_expression_laziness.py`; targeted
compile-time checks also live in `tests/run_python315_syntax_tests.sh`.

This laziness applies to the generator expression, not necessarily to its
source iterable: the current `range(...)` builtin still constructs a list, so
`(x for x in range(n))` inherits that separate range-memory limitation. Use a
lazy source such as `itertools.count()` when an unbounded or very large source
is needed. Async generator expressions (`async for` clauses or deferred
`await` expressions in a genexp body) are still rejected with an explicit
diagnostic. An `await` in the outermost iterable is evaluated immediately in
the surrounding async function, and the resulting genexp is an ordinary
synchronous generator. This does **not** affect lazy generator functions,
custom iterators, built-in iterator producers, or the
pull-based consumers documented in sections 8.10-8.11 and
`examples/live_iterator_semantics.py`.

**CPython 3.15 / PEP 798 result unpacking** is supported in comprehensions:

```python
flat = [*items for items in groups]       # flatten iterables into a list
unique = {*items for items in groups}     # flatten, then deduplicate
merged = {**mapping for mapping in maps}  # merge mappings; later keys win
g = (*items for items in groups)          # lazy generator; each items iterable is expanded on demand
sum(*items for items in groups)            # bare generator-expression argument
```

The unpacked result expression is evaluated once per innermost pass. `*`
results are expanded through the runtime iterable protocol; `**` currently
requires the engine's dictionary value type. Asynchronous list/set/dict
comprehension clauses await one `__anext__` result per body pass; they do not
drain the async iterator before running the body. Asynchronous generator
expressions remain explicitly unsupported. The CPython 3.15 differential
fixture for PEP 798 comprehension unpacking is
`examples/python315_unpack_comprehensions.py`; the lazy-generator-expression
fixture is `examples/generator_expression_laziness.py`.

Each list/dict/set comprehension has its own implicit scope: iteration
targets, including unpacked targets, do **not** leak into the containing
function or module, a surrounding comprehension, or a generator-expression
scope. The leftmost iterable is evaluated in the enclosing scope before the
comprehension's local targets take effect; later iterables, filters, and the
result/key/value expressions use the comprehension scope. Closures capture
comprehension targets through their own shared cells. Assignment-expression
(walrus) targets in a comprehension body still bind to the nearest real
function/module scope, with declared `global`/`nonlocal` behavior preserved;
PEP 572 still rejects rebinding any active comprehension target and walruses
inside an iterable expression. Plain `for`-statement targets continue to
follow their separate, intentionally leaking behavior. Differential coverage
for target isolation, same-name nested comprehensions, outer-iterable order,
closures, and walrus binding is in
`examples/comprehension_scope_isolation.py`; existing lambda and lazy-genexp
regressions remain in `examples/comprehension_lambda_freshness.py` and
`examples/generator_expression_laziness.py`.

A `lambda` written directly inside a comprehension's element/value
expression, filter condition, or iterable is now recreated fresh on every
relevant pass, defaults and all — **fixed**, see section 8.5's "freeze the
current loop variable" subsection for the exact mechanism and verification.

### 8.9 `input()` / `print()`

```python
name = input("Name: ")       # prompt is optional, exactly like CPython
print("a", "b", sep=", ", end="!\n")
```

Python 3's `print` is an ordinary identifier here, not a reserved
keyword: it can be assigned, used as a parameter or attribute, and shadowed
like any other name. Direct `print(*args, **kwargs)` calls are supported
alongside `sep=`/`end=`. Both input and printing match CPython's exact
stdout/stderr behavior for the supported forms, including how common value
types are stringified (`str(x)` formatting rules for
`int`/`float`/`bool`/`None`/`list`/`tuple`/`dict`/`set`). Legacy `u"..."`
and `U"..."` string prefixes are accepted and produce ordinary strings.
See `examples/print_identifier.py` and
`examples/print_identifier_binding.py` for regressions.

### 8.10 Built-in functions

Besides the type constructors (`int`/`float`/`str`/`bool`/`list`/`tuple`/
`set`/`dict`), `len`, `abs`, `min`/`max`, `sum`, `sorted`, `range`, and
`input` (all documented inline above), the following are also supported,
all matching CPython's exact return values and error messages:

```python
any(x > 10 for x in xs)        # True if any element is truthy (False if empty)
all(x > 0 for x in xs)         # True if every element is truthy (True if empty)
list(enumerate(xs))             # lazily yields (index, item) pairs
list(enumerate(xs, start=5))    # start the index counter elsewhere
list(zip(xs, ys))               # lazy pairs up to the shortest input
list(reversed(xs))              # live reverse iterator for list/tuple/str/bytes/bytearray/dict
round(3.14159)                  # round-half-to-even, returns int
round(2.675, 2)                 # 2.67 - correctly rounds the EXACT binary value,
                                 # matching CPython's famous float-rounding behavior
divmod(17, 5)                   # (3, 2) - floor division and modulo as a tuple
pow(2, 10)                      # same as 2 ** 10
pow(2, 10, 1000)                # modular exponentiation
pow(2, -1, 5)                   # modular multiplicative inverse (Python 3.8+)
chr(65)                         # 'A' (full Unicode code point range, UTF-8 encoded)
ord('A')                        # 65
repr(x)                         # same as str() for most types, quoted for str
bin(10)                         # '0b1010'
hex(255)                        # '0xff'
oct(8)                          # '0o10'
hash(x)                         # same hash for equal int/float/str/bool/tuple
list(map(str, xs))              # lazy map iterator; list() consumes it here
list(filter(lambda x: x > 0, xs))
```

`enumerate`, `zip`, `reversed`, `map`, and `filter` all return iterators;
they do not drain their inputs at construction time. `any`/`all`,
`sum`/`min`/`max`, membership fallback, synchronous/async `for`, and
comprehensions pull incrementally. `list`, `tuple`, `set`, `sorted`, and starred-unpacking forms that must
collect the remaining values still consume the whole iterator; fixed-arity
unpacking pulls only the requested values plus one to detect overflow.
See `examples/builtins_batch.py`, `examples/lambda.py`,
`examples/map_filter.py`, and `examples/live_iterator_semantics.py`.

```python
isinstance(5, int)                 # True
isinstance(5, (int, float))        # True - a tuple of types, any match wins
isinstance(True, int)              # True - bool is-a int, matching CPython
isinstance(5, bool)                # False
type(5)                            # <class 'int'>
type("hi")                         # <class 'str'>
type(caught_exc)                   # <class 'ValueError'> etc. for a caught exception value
a = [1, 2, 3]
id(a) == id(a)                     # True - same identity
id(a) == id([1, 2, 3])             # False - distinct objects
```
`isinstance`/`type` recognize the built-in types
(`int`/`float`/`str`/`bool`/`list`/`tuple`/`dict`/`set`/`NoneType`), plus,
for a caught exception value, its real dynamic exception "tag" name (see
section 8.3), **and now also a user-defined `class`** (see section 8.11):
`isinstance(x, SomeClass)` walks the single-inheritance base chain exactly
like CPython's own MRO, and `type(instance)` shows `<class
'__main__.ClassName'>` (module-qualified, matching CPython's own repr for
a top-level script's own classes - this engine has no real module system,
but every user program is its own `__main__`). `id()` returns a stable,
distinct integer per live container/object identity (backed by the
underlying heap pointer, like CPython's `CPython`-specific but
commonly-relied-on behavior), consistent for the object's lifetime.

```python
it = iter([10, 20, 30])            # or iter(a_custom_iterable_object)
next(it)                           # 10
next(it)                           # 20
next(it, "default")                # 30 (the default is only used once exhausted)
next(it, "default")                # "default" - no StopIteration raised
callable(len)                      # True
callable(42)                       # False
callable(some_instance)            # True iff its class defines __call__
```
`iter()`/`next()` support hand-written `__iter__`/`__next__` objects and
legacy `__getitem__(0, 1, ...)` sequence iteration. Synchronous loops,
comprehensions, `yield from`, and incremental consumers request one value
at a time; constructors such as `list()` still exhaust their input.
`callable()` checks for `K::Func` or a class instance defining `__call__`.

### 8.11 Classes (`class` statement)

```python
class Animal:
    def __init__(self, name, sound):
        self.name = name       # instance attribute - set directly on self,
        self.sound = sound     # no declaration needed, exactly like CPython
        self.energy = 10

    def speak(self):
        print(self.name + " says " + self.sound)

    def rest(self, amount):
        self.energy += amount  # augmented assignment to an attribute works too
        return self.energy


class Dog(Animal):             # single inheritance
    def __init__(self, name):
        super().__init__(name, "Woof")   # call the base class's __init__
        self.tricks = []

    def speak(self):
        super().speak()                   # call the base class's method...
        print(self.name + " wags its tail")  # ...then add more behavior

    def learn(self, trick):
        self.tricks.append(trick)


d = Dog("Rex")
d.speak()                      # Rex says Woof \n Rex wags its tail
d.learn("sit")
print(d.tricks)                # ['sit']

speak_fn = d.speak              # a bound method is a first-class value
speak_fn()                      # calling it later still works correctly

d.energy = 20                   # plain attribute write
print(d.energy)                 # 20

isinstance(d, Dog)               # True
isinstance(d, Animal)            # True - walks the base chain
type(d)                          # <class '__main__.Dog'>
```

`self` is just an ordinary first parameter - there's no special binding
magic for its name; whatever a method's first parameter is actually
called is what `super()` and the implicit instance-call binding use.
`__init__` is called automatically (with the constructor's arguments)
when a class is called as `ClassName(...)`; if a class (and none of its
bases) defines `__init__`, calling it with no arguments is fine (extra
arguments then raise `TypeError`, matching CPython's own default
`object.__init__` behavior). `__str__`/`__repr__` are recognized as
operator-overload hooks for `print()`/`str()`/`repr()` (falling back to a
generic `<ClassName object>` placeholder when neither is defined, and
`str()` falling back to `__repr__` when only that one is defined - both
matching CPython's exact fallback rule).

#### 8.11.1 Operator-overloading dunder methods — **Tier: IMPLEMENTED WITH DOCUMENTED LIMITATIONS**

A class can now define the following dunder methods, each consulted by
the matching core-language operator/builtin exactly where CPython would
consult it, falling back to the previous identity/default behavior only
when the method isn't defined at all:

| Dunder | Hooked by | Notes |
|---|---|---|
| `__eq__` | `==`, `!=` | Tried on the left operand first, then (if undefined there) the right operand's `__eq__` with arguments swapped, before falling back to identity. |
| `__hash__` | `hash()`, `dict` keys, `set` elements | Must return an `int`. Falls back to identity-hashing if undefined, except a class defining `__eq__` without `__hash__` is automatically unhashable, including through inheritance. |
| `__bool__` | `if obj:`, `bool(obj)`, `and`/`or`/`not` | Tried before `__len__`; both undefined ⇒ always truthy (CPython's default). |
| `__len__` | `len(obj)`, truthiness fallback | |
| `__add__`/`__radd__`, `__sub__`/`__rsub__`, `__mul__`/`__rmul__`, `__truediv__`/`__rtruediv__`, `__floordiv__`/`__rfloordiv__`, `__mod__`/`__rmod__`, `__pow__`/`__rpow__` | `+ - * / // % **` (and their `+= -= ...` augmented forms) | Left operand's own method is tried first; the reflected method on the right operand is tried only if the left side doesn't define one. |
| `__matmul__`/`__rmatmul__` | `@` and `@=` | `@` is *entirely* dunder-dispatch-only - there is no built-in matrix/array type (no numpy), so `3 @ 4` between plain numbers always raises `TypeError`, exactly like real Python. |
| `__lt__`, `__le__`, `__gt__`, `__ge__` | `< <= > >=` | Each operator consults its *own* matching dunder independently (not synthesized from `__lt__` the way `functools.total_ordering` would) - a class defining only `__lt__` still can't be compared with `<=` unless it also defines `__le__`, matching plain CPython without that decorator. The reflected comparison (`__gt__` for `<`, etc.) is tried on the right operand as a fallback. |
| `__iter__`, `__next__` | `for x in obj:`, `iter()`, `next()`, and iterable-consuming builtins (`list()`, `tuple()`, `set()`, `sum()`, `sorted()`, `min()`, `max()`, `enumerate()`, `zip()`, tuple/list-unpack, etc.) | Custom iterators are pulled one item at a time; see the iterator and materialization notes below. |
| `__getitem__`, `__setitem__` | `obj[i]`, `obj[i] = v` | |
| `__contains__` | `in`, `not in` | Falls back to scanning via the iteration protocol if `__contains__` isn't defined (matching CPython's own fallback). |
| `__call__` | `obj(...)` | Makes an instance a first-class callable value anywhere a function would be accepted (`sorted(xs, key=my_callable_obj)`, stored in a list/dict, etc.), not just the immediate `obj(...)` call-site shape. |
| `__enter__`, `__exit__` | `with obj as x:` | Already fully generic (dispatches by plain method-name lookup, exactly like any other method) - not new this round, just confirmed/tested as part of this pass. |

```python
class Vector:
    def __init__(self, x, y):
        self.x, self.y = x, y
    def __add__(self, other):
        return Vector(self.x + other.x, self.y + other.y)
    def __eq__(self, other):
        return self.x == other.x and self.y == other.y
    def __repr__(self):
        return f"Vector({self.x}, {self.y})"

print(Vector(1, 2) + Vector(3, 4))   # Vector(4, 6)
print(Vector(1, 2) == Vector(1, 2))  # True
```

See `examples/dunder_protocol.py` for a complete, CPython-byte-for-byte-
verified walkthrough covering every dunder above (arithmetic + reflected
operators, rich comparisons feeding `sorted()`/`min()`/`max()`, `__hash__`
feeding `set` dedup, a custom `__iter__`/`__next__` iterator class used by
a `for` loop and by `list()`/`sum()`, `iter()`/`next()` (including the
two-argument default-suppressing form and `StopIteration` propagation),
`__call__`, `__getitem__`/`__setitem__`, `__contains__`, and
`__enter__`/`__exit__`).

**Dunder-protocol notes and disclosed narrowings:**
- ~~**`__eq__` without `__hash__` does not auto-unhash the instance.**~~ — **FIXED**: class registration now models the implicit `__hash__ = None` rule. Direct `hash()` on an affected instance raises `TypeError: unhashable type: 'ClassName'`; class and instance lookup expose the disabled slot as `None`; an explicit `__hash__` restores hashing, and the effective result follows the MRO. Dict/set operations add CPython 3.15's contextual `cannot use ... as a dict key` / `set element` wrapper around `TypeError`s raised during hashing. Verified equality-only classes, explicit hashes, inherited equality/hash combinations, explicit `__hash__ = None`, nested unhashable tuple members, custom hash errors, and empty-container lookup against CPython 3.15.2. See `examples/dunder_hash_auto_unhash.py`.
- ~~**No real `NotImplemented` sentinel.**~~ — **FIXED**: `NotImplemented`
  is now a genuine singleton value (`pyrt::Val::notImplemented()`,
  implemented with the exact same cached-singleton `K::Object` pattern as
  the pre-existing `Ellipsis`/`...` - see its own doc comment in
  `runtime/pyrt.hpp`), with correct `repr()`/`str()`
  (`"NotImplemented"`), `type().__name__`
  (`"NotImplementedType"`), identity (`NotImplemented is NotImplemented`
  is `True`), and truthiness (`bool(NotImplemented)` is `True`, matching
  CPython's own current behavior - CPython additionally emits a
  `DeprecationWarning` there since 3.9, not replicated since this engine
  has no `warnings` module). Real CPython's two-way binary-operator
  dispatch is now also genuinely implemented, not simplified: `opAdd`/
  `opSub`/`opMul`/`opTrueDiv`/`opFloorDiv`/`opMatMul`/`opMod`/`opPow`
  (via the shared `tryDunderBinOp` helper) and the rich-comparison
  operators `opLt`/`opLe`/`opGt`/`opGe`/`valEq` (`<`/`<=`/`>`/`>=`/`==`)
  all now recognize a dunder method that explicitly returns
  `NotImplemented` and correctly try the *reflected* method on the other
  operand next, exactly matching real CPython - previously, a method that
  existed but wanted to defer (the normal, idiomatic way for a class to
  say "I don't know how to combine with this type, maybe you do") had its
  `NotImplemented` return value used as a literal result instead, which
  is a real, now-fixed, previously-undisclosed-as-fixed correctness gap.
  Verified byte-for-byte against CPython for both the successful-
  fallback case (`Meters.__add__` deferring on a non-`Meters` operand,
  `Meters.__radd__` handling it) and the both-sides-opt-out failure case
  (a correct `TypeError: unsupported operand type(s) for +: 'Meters' and
  'int'`), plus `functools.total_ordering`-style classes with only some
  comparison dunders defined. See `examples/dunder_protocol.py` for
  regression coverage and the full test suite (79/79 passing, unaffected
  benchmark - the common non-`K::Object` numeric/string/container fast
  paths are completely untouched by this change).
- ~~**Comparison `TypeError`s always said `'<'` regardless of the actual
  operator used** (`a <= b` against two instances of a class with no
  comparison dunders raised `'<' not supported ...` instead of the
  CPython-correct `'<=' not supported ...`)~~ — **FIXED** as part of the
  same pass: `cmpOrdered`'s fallback error (and its recursive per-element
  calls for list/tuple ordering, and its enum-primitive-unwrapping
  retry) now takes and threads through the real operator symbol, matching
  CPython exactly for all four of `<`/`<=`/`>`/`>=`, including the
  not-entirely-obvious case of a *nested* element comparison inside a
  list/tuple ordering reporting the *outer* operator symbol (verified:
  `[A()] <= [A()]` for a plain `A` with no comparison dunders raises
  `'<=' not supported between instances of 'A' and 'A'`, not a
  hardcoded `'<'`, even though list/tuple ordering is itself always
  implemented via a flat `<`-style lexicographic scan internally).

**Iterator protocol, lazy consumers, and built-in iterators (CPython 3.13.18 historical and 3.15.2 current differential coverage):**
- `iter(obj)` calls `__iter__` and validates that the result is an iterator;
  if `__iter__` is absent, legacy sequence iteration calls
  `__getitem__(0)`, `__getitem__(1)`, ... lazily until `IndexError`.
  `next(it, default)` suppresses only `StopIteration`. CPython 3.15's
  invalid-return diagnostic is version-specific and is checked in
  `examples/live_iterator_semantics.py`.
- Synchronous loops, comprehensions, `yield from`, custom-membership
  fallback, and `any`/`all`/`sum`/`min`/`max` pull values incrementally.
  `map`, `filter`, `enumerate`, `zip`, and `reversed` create lazy iterators;
  `map` accepts multiple iterables and ends at the shortest. Async loops
  and async comprehensions await one `__anext__` result per pass rather
  than pre-draining the source.
- List and bytearray forward iterators observe current values by index;
  bytes, tuples, and Unicode strings iterate their corresponding elements
  (strings are split by Unicode code point). Reverse iterators are
  available for lists, tuples, strings, bytes, bytearrays, dicts, and dict
  views; mutable-container mutation behavior is covered by the regression.
- Dict key/value/item views stay connected to their mapping; key and item
  views implement tested equality and set-like operations, and reverse
  iteration is supported. Dict iterators detect size changes, and set
  iterators detect size changes. The materializers tested here include
  iterable-pair `dict` construction/`update`, `list.extend`, set updates,
  bytes construction, and staged `bytearray.extend` validation.
- Generator expressions are lazy, one-shot iterators; their evaluation
  timing and implicit target scope are different from list/set/dict
  comprehensions. The focused CPython differential is in
  `examples/generator_expression_laziness.py`. As with other still-evolving
  runtime areas, uncommon mutation/error-message combinations outside the
  regression matrix may differ from CPython; see
  `examples/live_iterator_semantics.py` and
  `examples/async_iterator_laziness.py` for the persistent checks.

See `examples/classes.py` for a complete, CPython-byte-for-byte-verified
walkthrough (inheritance, multi-level `super()` chains, bound methods,
chained/augmented attribute assignment, independent instances, lists of
objects, and a class with no explicit `__init__`).

**⚠️ STALE SECTION NOTICE**: most of the bullets below describe this
engine's class system from an EARLIER point in the project's history and
have since been superseded by real implementations, in later work
sessions, that were never back-ported into this list's wording (only
spot-fixed elsewhere, leaving this canonical narrowings list internally
inconsistent with the rest of the document). Current, accurate status
for the items below: **multiple inheritance IS supported** (real C3
linearization - `class Foo(Base1, Base2):` works, `super()` resolves
cooperatively along the full MRO, including diamonds - see
`examples/multiple_inheritance.py`); **explicit two-argument
`super(Dog, self)` IS supported** alongside the zero-argument form;
**class-level (shared) attributes ARE supported** (`class Foo: count =
0`, shared until an instance shadows it, exactly like CPython);
**`@property` IS supported** (getters and setters, plus the general
`__get__`/`__set__` descriptor protocol - see `examples/descriptors.py`);
**`@dataclass` IS supported**; **abstract base classes/`@abstractmethod`
ARE supported** (via the `abc` module shim); **a bare class name IS now
a first-class value** (`cls_var = Dog; cls_var(...)`,
`isinstance(x, (Dog, cls_var))`, passing a class as an ordinary function
argument all work - this specific sub-point was fixed as a direct side
effect of the `__new__`/`cls()`-callable/`object` builtin work - see
section 10's corresponding changelog entry); **`__new__` IS now called**
(see that same changelog entry). Genuinely still accurate/current:
`metaclass=` arguments parse but have no real invocation hook;
`@staticmethod`/`@classmethod` work exactly as described below
(including the `cls`-is-a-plain-string model, now with `cls()`/
`cls.ATTR` support added per section 10); `super()` is still restricted
to the `super().method(...)`/`super(Cls, self).method(...)` call-site
shapes (storing it or reading a plain attribute off it is still
rejected); classes are still module-(top-)level only; subclassing a
genuine built-in type (`class Foo(list): ...`) is still rejected.
**`__slots__` is now a real, enforced storage restriction** (no longer
just parsed-and-ignored) - see section 11's changelog for the exact
implemented semantics.
- **Metaclass arguments** (`class Foo(Base, metaclass=Meta):`) are
  accepted but `Meta` is never actually invoked to build the class - a
  real, still-current, disclosed narrowing (see section 10's `__new__`
  changelog entry and section 11's open punch-list). `class Foo(object):`
  is accepted and treated identically to no base at all.
- **`@staticmethod` and `@classmethod` are supported** (as the only two
  recognized method decorators - `@property` and any other decorator are
  still rejected with a clear diagnostic). **Tier: IMPLEMENTED WITH
  DOCUMENTED LIMITATIONS.**
  - `@staticmethod`: the method is called with exactly the given
    arguments - no implicit first argument at all - when called as
    `instance.method(...)`. **Calling it directly via the class name**
    (`ClassName.method(...)`, with no instance) **is not supported** -
    classes aren't first-class values in this engine (see the
    constructor-call-only bullet below), so there is no `ClassName` value
    to call `.method` on in the first place.
  - `@classmethod`: the first parameter (conventionally named `cls`)
    receives **the receiver's actual runtime class name as a plain Python
    `str`, not a real class/type object** - this engine has no class/type
    object model at all. Polymorphic dispatch is still correct (calling
    an inherited, non-overridden classmethod through a *subclass*
    instance binds `cls` to the subclass's name, matching CPython's own
    `cls = type(obj)` binding rule) - differential test:
    `examples/known_limitations/classmethod_sanity.py` (deliberately
    outside the CPython-diffed `examples/` regression corpus, since its
    output can never byte-match CPython's real `<class '...'>` reprs -
    see that file's own header comment). Concretely unsupported inside a
    classmethod body because of the plain-string model: `cls()` as an
    alternate-constructor pattern (calling a `str` raises the same
    `TypeError: 'str' object is not callable` as calling any other
    string), `cls.SOME_ATTR`, `isinstance(x, cls)`. `cls == "ClassName"`
    and printing/formatting `cls` as a plain string both work exactly as
    documented.
  - Differential (byte-for-byte CPython-verified) test for
    `@staticmethod`: `examples/static_class_methods.py`.
- **Operator-overloading dunders are now supported** - see section 8.11.1
  above for the full list (`__eq__`, `__hash__`, `__bool__`, `__len__`,
  arithmetic/reflected dunders, `__matmul__`/`@`, rich comparisons,
  `__iter__`/`__next__`, `__getitem__`/`__setitem__`, `__contains__`,
  `__call__`) and the current disclosed edge cases. Automatic unhashing
  for `__eq__`-only classes and pull-based iterator behavior are now
  implemented; a real `NotImplemented` sentinel with genuine two-way
  dispatch is also supported, see section 11's changelog.
- ~~No multiple/keyword-only inheritance features: no abstract base
  classes, no `super()` with explicit arguments, no cooperative multiple
  inheritance~~ — **FIXED**, all now supported: real C3-linearized
  multiple inheritance (`super()` cooperatively walks the actual
  instance's full MRO, correctly handling diamonds), explicit
  `super(Dog, self).method(...)` (verified against CPython -
  `super(B, self).greet()` form), and abstract base classes/
  `@abstractmethod` via the `abc` module shim.
- **`super()` may only appear as `super().method(...)` or
  `super(Cls, self).method(...)`** - the immediate receiver of a method
  call (either the zero-argument or explicit-two-argument form). Storing
  it (`s = super()`) or reading a plain attribute off it (`super().x`,
  as opposed to calling a method on it) is still rejected with a clear
  diagnostic.
- **Classes are module-(top-)level only** - `class Foo: ...` nested
  inside a function/`if`/`for`/`while`/`try` block is rejected with a
  clear diagnostic (a plain top-level `class` can still be used freely
  from inside any function, same as any other module-level name).
- ~~A class name is only a valid constructor-call callee~~ — **FIXED**: a
  bare class name is now a real first-class value too (`cls_var = Dog;
  cls_var(1, 2)` constructs exactly like `Dog(1, 2)`;
  `isinstance(x, (Dog, cls_var))`; passing a class itself as an ordinary
  function argument) - see section 10's `__new__`/`cls()`-callable/
  `object` changelog entry for how this was fixed (a direct side effect
  of making `pyrt::callVal` recognize a class-name-holding value).
- ~~No dataclasses, no `__slots__`, no properties, no abstract
  methods.~~ — **FIXED, including `__slots__`**: `@dataclass`,
  `@property` (getters/setters + general descriptor protocol), abstract
  methods (`abc`/`@abstractmethod`), and now real, enforced `__slots__`
  (storage restriction, MRO-wide "any un-slotted ancestor grants
  `__dict__`" rule, CPython-matching `AttributeError` wording) are all
  supported - see section 11's changelog for `__slots__`'s exact
  implemented semantics and its one disclosed narrow gap (the obscure
  bare-slot-name-only `AttributeError` message CPython gives for
  deleting an already-declared-but-currently-unset slot).
- **Raising/catching actual class instances isn't integrated with
  `try`/`except`** - `class MyError(Exception): ...` followed by `raise
  MyError("x")`/`except MyError:` does *not* go through the real
  single-inheritance class system described here; it continues to use
  this engine's separate, pre-existing bare-name exception "tag"
  mechanism (see section 8.3's narrowings) - the two features are not yet
  unified. A custom exception class otherwise works fine as an ordinary
  class (you can construct it, call its methods, etc.) - it just isn't
  `raise`/`except`-aware via its class identity.

### 8.12 Imports (`import` statement)

```python
# mathutils.py
PI = 3.14159

def area(r):
    return PI * r * r

class Circle:
    def __init__(self, r):
        self.r = r
    def area(self):
        return PI * self.r * self.r

print("mathutils loaded")
```

```python
# main.py
import mathutils
import mathutils as mu
from mathutils import area, PI
from mathutils import area as compute_area

print(mathutils.area(2))      # 12.56636  - module.attr syntax
print(mu.area(2))             # 12.56636  - aliased module.attr syntax
print(area(3))                # 28.274... - bare name from `from ... import`
print(compute_area(3))        # 28.274... - renamed from `... import x as y`
print(PI)                     # 3.14159
c = mathutils.Circle(4)
print(c.area())                # 50.26544 - a class works fine through a module too
```

Running `main.py` prints `mathutils loaded` exactly once (the first time
`mathutils` is imported anywhere, matching real Python's "a module's
top-level code runs once, the first time it's imported" rule - the second
`import mathutils as mu` line is a free no-op, like CPython's own
`sys.modules` cache), followed by the six values shown above - byte-for-
byte identical to CPython (see `examples/imports.py` +
`examples/import_helper.py`).

**Supported forms**: `import a`, `import a as b`, `import a, b as c` (one
statement, several modules); `from a import x`, `from a import x as y`,
`from a import x, y as z` (including the parenthesized form, `from a
import (x, y)`); `from a import *`.

**CPython 3.15 / PEP 810 lazy-import syntax** is also parsed and lowered:
`lazy import module` and `lazy from module import name`. The `lazy` spelling
is a soft keyword, so it remains an ordinary identifier elsewhere. The
parser enforces CPython's placement restrictions: these imports are allowed
at module scope (including module-level `if`/loop/`with` suites), but not
inside functions, classes, or `try`/`except`/`else`/`finally` suites; lazy
star imports and lazy `__future__` imports are rejected. The grammar also
parses relative forms, but the same dotted/package-resolution limitation as
ordinary imports applies. **This does not implement CPython's deferred-import
runtime semantics.** Codegen lowers supported lazy imports exactly like their
ordinary counterparts through this engine's transpile-time/eager
module-expansion path; there is no lazy proxy and no delayed import failure.
The regression fixture is
`examples/python315_lazy_imports.py`.

**Resolution (genuinely zero runtime cost - see "How this compiles"
below)**: for `import name` (or `from name import ...`), `name.py` is
searched for, in order: (1) the directory containing the main file you
passed to PyToCp-Piler; (2) every `-I` directory given on the command line, in the
order given; (3) - only if still not found - every directory in a
discovered `python3`/`python` interpreter's own `sys.path` (its stdlib,
site-packages, and script directory), letting you reach a real Python
installation's modules without copying them anywhere. **Most real
CPython standard-library modules still won't compile** even once found -
they commonly use syntax/features this engine doesn't support yet
(C extensions, real `metaclass=` invocation, dotted/package-relative
imports, and so on - generators/`yield` and decorators are both now
supported, so those two no longer block a module on their own) - you'll
get a clear compile error naming the first unsupported
construct, never a silent wrong answer. This mainly helps with simple,
pure-Python modules: your own helper files, or a third-party pure-Python
package's simpler modules. If no module named `name.py` is found
anywhere (and no `python3`/`python` was even found on `PATH` to search),
you get a clear "no module named" error listing every directory that was
checked.

**How this compiles (the "fastest in the world" part)**: there is no
runtime "module object" anywhere in this engine - `import` is entirely a
*transpile-time* operation. An imported file's own `def`/`class`
statements are merged directly into the single generated C++ program's
top level (functions stay plain, free C++ functions; classes go through
the exact same `lowerClasses` machinery described in section 8.11), and
`module.attr`/`module.method(...)` syntax is rewritten, at compile time,
into a direct, unqualified reference/call - there is no dictionary
lookup, no indirection, and no wrapper object of any kind standing
between your code and the imported function. A module's own top-level
code that isn't a `def`/`class` (e.g. `print("mathutils loaded")` above)
is collected into a small synthetic function that runs exactly once, at
the exact point the `import` statement appeared, matching CPython's own
timing - and because this engine already de-duplicates repeated imports
of the very same file at compile time, importing the same module from
ten different files costs nothing extra either. The net effect: an
imported function runs at *exactly* the same native speed as if you had
pasted its source directly into your main file by hand.

**Narrowings (documented, not silent)**:
- **No dotted/package imports** - `import os.path`, `import
  mypackage.module`, and package directories (with or without
  `__init__.py`) are not supported; only flat, single-file modules
  (`import mathutils`) are. A dotted import name is rejected with a
  clear diagnostic, not silently misresolved.
- **Imports are still flattened, not full runtime modules.** Import
  statements nested in functions and ordinary control-flow suites are
  expanded at their source location (see `examples/syntax_gap_batch2.py`),
  but module aliases are compile-time, file-wide rewrites rather than
  first-class module objects. Imports inside class bodies remain rejected
  by the narrower class-body model in section 8.11. PEP 810 `lazy` syntax
  is accepted, but as noted above it uses the same eager/transpile-time
  import lowering as an ordinary import.
- **No automatic per-module namespacing** - unlike real Python, where
  two different modules can each privately define their own `area`
  function with no conflict, this engine merges every imported file's
  top-level names directly into one flat, shared namespace. If the main
  program and an imported file (or two different imported files) both
  define a top-level name with the exact same spelling, that's a **hard
  compile error** (not an arbitrary, silently-picked winner), with a
  message telling you to rename one of them or use `from x import name
  as other_name` to disambiguate. In exchange for this one narrowing,
  `from x import name` needs no runtime indirection at all in the
  ordinary (unaliased) case - see "How this compiles" above.
- **A module accessed via `import x [as y]` is not a first-class
  value** - only the exact `y.attr` / `y.method(...)` syntax shapes are
  recognized (rewritten at compile time, per above); passing `y` itself
  as a value, printing it, or assigning it to something is not
  supported and reports a plain "name not defined" error (since, after
  compilation, `y` never actually exists as a real value of any kind -
  it was only ever a compile-time alias). Reusing the name `y` for
  anything else at all (a variable, a function parameter, a `for`-loop
  target, anywhere in the same file, at any nesting depth) is also
  rejected with a clear diagnostic - this engine's `y.attr` rewrite has
  no scope-awareness of its own, so allowing `y` to be shadowed could
  otherwise silently rewrite the wrong thing.
- **Module resolution and a module's own top-level non-`def`/`class`
  binding forms other than plain `name = value` / tuple-unpack (e.g. a
  name only ever bound inside a module-level `for`/`if` block, which is
  an unusual pattern for an importable library module to begin with)
  aren't tracked by the cross-file name-collision check** above - an
  unusual enough shape that it's called out here rather than silently
  risked.
- **Diagnostics for an error that originates inside an *imported* file,
  raised by a pass that runs after import resolution** (scope analysis,
  type inference, codegen) **may show the main file's line-numbering
  context instead of the imported file's own** - this engine attributes
  each compile run's line/column display to one file's text. The error
  *message* itself always names the real file and the real problem
  correctly (and every error raised *during* import resolution itself -
  "no module named", "circular import detected", "module 'x' has no
  attribute 'y'", name-collision errors - already states the real
  absolute file path directly in its text) - only the source-line
  snippet/caret shown alongside a small remaining class of downstream
  errors can point at the wrong document. Never a silent miscompile,
  just occasionally an imprecise pointer to a correct diagnosis.
- **Circular imports are detected and rejected** with a diagnostic
  spelling out the full `a -> b -> a` chain, never a silent infinite
  loop or a partially-initialized-module bug (which is how CPython
  itself sometimes handles circular imports, inconsistently depending on
  exactly what each module references at import time) - raising a clear
  compile error here instead is a deliberate, stricter, honest
  improvement over replicating that CPython inconsistency.
- **Raising/catching a custom exception class through an import isn't
  integrated with `try`/`except`** - same narrowing as section 8.11's
  last bullet; it applies whether the class is defined locally or
  imported from another file.

---

### 8.13 `with` statement

**Tier: FULLY IMPLEMENTED AND TESTED** (differential, byte-for-byte
CPython-verified — `examples/with_stmt.py`).

```python
class Resource:
    def __init__(self, name):
        self.name = name
    def __enter__(self):
        print("enter", self.name)
        return self
    def __exit__(self, exc_type, exc_val, exc_tb):
        print("exit", self.name, exc_val is not None)
        return False   # don't suppress

with Resource("a") as r:
    print("inside", r.name)

with Resource("x") as x, Resource("y") as y:   # multiple items, right-to-left nesting
    print(x.name, y.name)

with Resource("noname"):                        # 'as' is optional
    print("no binding needed")
```

Implemented entirely as a compile-time rewrite (`Codegen::lowerWithAndMatch`,
runs once per whole program, right after class-lowering and before any
scope/codegen pass) into ordinary `try`/`except`/`else`/`Assign` nodes
that call `__enter__`/`__exit__` through the exact same dynamic
method-dispatch machinery (`pyrt::methodCall`) any other method call
uses — there is no separate "context manager" runtime concept at all.
`with A() as a, B() as b:` desugars to `with A() as a: with B() as b:
...` (correct enter/exit nesting order, verified in the differential
test's `nested_exit_order` case). An exception raised in the body is
passed to `__exit__`; a truthy return from `__exit__` suppresses it
(`suppress_exception` in the test), anything else propagates
(`propagate_exception` in the test); the normal (no-exception) path calls
`__exit__(None, None, None)`.

**Disclosed narrowing**: `__exit__`'s first two arguments (normally the
exception's *type* and its *instance*, as two separate values in real
CPython) are both bound to the same caught exception value here — this
engine has no separate "exception class object" distinct from the raised
value itself. A context manager that only checks "was there an
exception" (`exc_val is not None` — overwhelmingly the common real-world
pattern, and exactly what the differential test exercises) behaves
identically to CPython either way; one that specifically inspects or
compares the *type object* passed as the first argument does not.

### 8.14 `match` statement (structural pattern matching)

**Tier: FULLY IMPLEMENTED AND TESTED** (differential, byte-for-byte
CPython-verified — `examples/match_stmt.py`, covering every pattern kind
below together with guards).

```python
match command.split():
    case [action]:
        run(action)
    case [action, obj]:
        run(action, obj)
    case ["go", direction] if direction in ("north", "south"):
        move(direction)
    case Point(x=0, y=0):
        print("origin")
    case {"type": "circle", "r": r, **extra}:
        draw_circle(r, extra)
    case [1, 2] as whole:
        print("matched", whole)
    case 1 | 2 | 3:
        print("small")
    case _:
        print("no match")
```

Implemented entirely as a compile-time rewrite (same
`Codegen::lowerWithAndMatch` pass as `with`, immediately above) into an
ordinary chain of `if`/`Assign` nodes with no new runtime support at all.
Each `case` is independently gated behind a synthetic `if not
__wmMatched:` check (`__wmMatched` starts `False` and is set `True` only
once some case's pattern *and* optional guard have both actually
succeeded) so that "first matching case (whose guard also passes) wins,
exactly one case body ever runs" holds regardless of how a particular
case's pattern compiles down (a structural test, a bare always-matching
capture, a guard, or any mix) — see `compileCaseClause`'s doc comment in
`src/compiler/codegen.cpp` for the specific, now-fixed bug class this design
avoids (an earlier version tried to infer "this case always matches,
stop chaining" from the *shape* of its compiled statements, which
silently discarded every later `case` the first time a case combined a
capture/wildcard pattern with a bind or a guard).

Supported pattern kinds, each lowered to a straightforward structural
test plus bind-`Assign`s (binds only become visible once the *whole*
pattern has matched — matching CPython's atomic-binding guarantee, so a
case that structurally matches but then fails its guard, or fails a
later sub-pattern, never leaks a partial capture):
- **Literal** (`case 1:`, `case "x":`, `case True:`, `case None:`) — `==`
  comparison (matching CPython's own rule, including the `1 == True`
  identity-adjacent quirk — verified in the differential test's
  `literal_test(True)` case, which correctly falls through to the `1 | 2
  | 3` branch exactly like real Python).
- **Capture** (`case x:`) / **Wildcard** (`case _:`) — always match;
  capture binds the (sub-)value to the name.
- **Or** (`case 1 | 2 | "x":`) — first alternative that structurally
  matches wins; every alternative must bind exactly the same set of
  names (a hard compile error otherwise, matching CPython's own rule).
  Binding differences *across* alternatives of a nested sub-pattern are
  still correctly scoped per the differential test's
  `or_pattern_with_binding` case (`case [1, y] | [y, 1]:`).
- **As** (`case [a, b] as whole:`) — binds the wrapped pattern's capture
  *and* the whole matched value.
- **Sequence** (`case [a, b]:`, `case (a, *rest, b):`) — requires
  `isinstance(subject, (list, tuple))` plus either an exact length match
  (no star) or a minimum-length match (with a `*name`/`*_` star, which
  always captures a fresh `list` of the un-claimed middle elements,
  matching CPython's own star-capture-is-always-a-list rule regardless of
  the subject's own type). **Disclosed narrowing**: only `list`/`tuple`
  are recognized as sequences — real CPython matches any
  `collections.abc.Sequence` (excluding `str`/`bytes`/`bytearray`); this
  engine has no general sequence-protocol/ABC model to check against.
- **Mapping** (`case {"k": p, **rest}:`) — requires
  `isinstance(subject, dict)`; each literal key is tested for presence
  (`in`) then its value recursively matched; `**rest` (if present)
  captures every remaining key/value pair into a fresh `dict` via a
  plain `for`-loop-and-filter (not a `dict` comprehension, to avoid
  depending on that path's nested-unpack-with-filter shape being
  otherwise exercised). A bare `case {}:` matches **any** dict regardless
  of size (no length check — correctly differs from the Sequence case's
  `case []:`, matching CPython's own, intentionally asymmetric rule;
  verified by the differential test's `mapping_test({'foo': 'bar'})`
  case).
- **Class** (`case Point(x=0, y=y):`, `case package.Point(0):`) —
  `isinstance(subject, ClassName)` plus recursively matched keyword or
  positional sub-patterns. Positional slots resolve through a statically
  recognized `__match_args__ = (...)` tuple, with a compile-time
  diagnostic if the pattern asks for more positions than the tuple lists
  (CPython reports that particular error at runtime). Dotted class names
  are accepted by the grammar, but this transpiler's flattened module
  model resolves them by their final class-name component; the qualifier
  is not a runtime namespace check.

### 8.15 Additional built-in types: `bytes`, `bytearray`, `frozenset`, `complex` — **Tier: CORE SUPPORT IMPLEMENTED AND TESTED**

These four types are real, distinct runtime types (not aliases/disguised
reuses of `str`/`set`/`float`) with the core `repr()`, hashing,
truthiness, and operator behavior listed here. The current primary
byte-for-byte differential target is CPython 3.15.2; earlier 3.13.18
checks predate some version-specific diagnostic updates. This is not a
claim that every method on these built-in types is implemented. See
`examples/bytes_test.py`, `examples/bignum_edges.py`,
`examples/frozenset_test.py`, and `examples/complex_test.py`.

#### `bytes` / `bytearray`

```python
a = b"hello"                       # bytes literal
b = bytearray(b"hello")            # mutable counterpart
c = bytes()                        # b''
d = bytes(5)                       # 5 zero bytes: b'\x00\x00\x00\x00\x00'
e = bytes([65, 66, 67])            # from an iterable of 0-255 __index__ values: b'ABC'
f = bytearray(5)                   # mutable, 5 zero bytes
g = bytearray([1, 2, 3])
int.from_bytes(b"\x01\x02", "big") # 258; signed= accepted
bool.from_bytes(b"\x02")           # True
(258).to_bytes(2, "big")           # b"\x01\x02"

a + b"world"                       # concatenation (bytes + bytes -> bytes)
bytearray(b"abc") + b"def"         # bytes + bytearray (either order) -> bytearray
b"ab" * 3                          # repetition, either operand order
len(a); a[0]; a[-1]; a[1:3]        # len/indexing (-> int)/slicing (-> same type as source)

p = bytearray(b"hello")
p[0] = 72                          # single-byte assignment, 0-255 only
p[0] = 300                         # raises ValueError: bytes must be in range(0, 256)
del p[0]                           # item deletion (bytearray only - bytes is immutable)

104 in a                           # int-in-bytes membership
b"ell" in a                        # sub-bytes membership
for byte in b"AB": ...             # iterates to ints (65, 66) - NOT 1-char strings
list(b"AB")                        # [65, 66]

bool(b""); bool(b"x")              # falsy/truthy by length, like str/list

"hello".encode()                   # str -> bytes, UTF-8 by default
b"hello".decode()                  # bytes -> str, UTF-8 by default

b"hello".hex()                     # '68656c6c6f'
b"hello".count(b"l"); b"hello".count(108)  # 2; integer needles are one byte
b"hello".count(b"")                # 6 (empty needle counts len + 1)
b"hello".find(b"l"); b"hello".find(108)  # 2; -1 if absent
b"hello".rfind(b"l")                # last match; `index`/`rindex` raise if absent
b"hello".find(b"l", 3, 5)            # optional start/end bounds use __index__
b"-".join([b"a", b"b", b"c"])      # b'a-b-c'

ba = bytearray(b"abc")
ba.append(100); ba.extend(b"ef")   # mutators, bytearray only
ba.insert(0, 90); ba.pop(); ba.clear()
b"abc".append(1)                   # AttributeError - bytes is immutable, has no .append

{b"a", b"b"}                       # bytes is hashable - works as a set element/dict key
hash(b"abc") == hash(b"abc")       # True, consistent hashing
sorted([b"c", b"a", b"b"])         # lexicographic ordering by byte value
b"abc" < b"abd"                    # ordering comparisons; bytes and bytearray compare equal
b"abc" < bytearray(b"abd")         # across the two types when contents match
```

`bytes` is immutable (like `str`/`tuple`) and hashable; `bytearray` is
mutable (supports item assignment, `del`, `.append`/`.extend`/`.insert`/
`.pop`/`.clear`) and therefore *not* hashable, matching CPython. A `bytes`
and a `bytearray` with identical contents compare `==` to each other (and
hash the same), exactly like CPython. `isinstance`/`type()` report the
real, distinct type names (`bytes`/`bytearray`), not `str`. `bytes(n)` and
`bytearray(n)` use `__index__` with checked index-size conversion; iterable
items use `__index__` and the constructor-specific
`ValueError: bytes must be in range(0, 256)` message. The implemented
`bytes`/`bytearray` search methods accept a bytes-like needle or an
integer/`__index__` value from 0 through 255, support optional start/end
bounds, and validate invalid inputs with `TypeError`/`ValueError` rather
than narrowing or dereferencing an invalid value. BigInt-aware
`int.from_bytes()`/`int.to_bytes()` are supported (including signed and
endianness options), and `bool.from_bytes()` returns a `bool`.

#### `frozenset`

```python
a = frozenset([1, 2, 3])
b = frozenset({2, 3, 4})
a.union(b); a.intersection(b); a.difference(b); a.symmetric_difference(b)
a.issubset(frozenset([1, 2, 3, 4])); a.issuperset(frozenset([1, 2]))
a.isdisjoint(frozenset([9, 10]))
len(a); 3 in a
a == frozenset([3, 2, 1])          # order-independent equality
a == {1, 2, 3}                     # compares equal to a plain set with the same members
a.copy()
d = {frozenset([1, 2]): "hello"}   # hashable - usable as a dict key or set element
a.add(5)                           # AttributeError - frozenset is immutable, has no .add
frozenset()                        # frozenset() - empty-frozenset repr matches CPython exactly
```

`frozenset` shares the real open-addressing hash-table backing with the
mutable `set` type for every read-only operation, but exposes none of
`set`'s mutating methods (`.add`/`.remove`/`.discard`/`.update`/etc. all
correctly raise `AttributeError` on a `frozenset` instance) and is itself
hashable (derives its hash from its frozen member set), so it can be used
as a dict key or nested inside another set — something a plain mutable
`set` can never do in either CPython or here.

#### `complex`

```python
a = 3 + 4j                 # complex literal (imaginary suffix j/J on an int or float literal)
b = complex(3, 4)          # equivalent, via the two-argument constructor
complex()                  # 0j
complex(3)                 # (3+0j) - real-only from an int/float
complex(1+2j, 3)           # (1+5j) - accepted, but CPython 3.15 emits a DeprecationWarning
complex("3+4j")            # parses a string form, including "(3+4j)", " 3+4j ", "4j", "-j"
complex("3 + 4j")          # ValueError: complex() arg is a malformed string (no spaces around the sign)

a + b; a - b; a * b; a / b          # arithmetic; division raises ZeroDivisionError on a zero divisor
a == b; a == 3+4j; a != b           # equality (no ordering - see below)
a.real; a.imag                      # component access -> float, even for an all-int-valued literal
(3).real; (3).imag                  # int/float also expose .real/.imag (0 for int .imag)
a.conjugate()                       # (3-4j)
abs(3 + 4j)                         # 5.0 - the complex modulus, always a float
-a; +a                              # unary negate/plus, exact IEEE sign-of-zero preserved (-0j vs 0j)
bool(0j); bool(1j)                  # falsy only when both real and imaginary parts are zero

a ** 2; a ** -1; a ** 0.5           # integer and non-integer/complex exponents, CPython-exact rounding
(0+0j) ** -1                        # ZeroDivisionError: zero to a negative or complex power (CPython 3.15 wording)

1 + 2j; 2j + 1; 2 * (1+1j)          # mixed int/float/complex arithmetic promotes to complex
3j < 4j                             # TypeError: '<' not supported between instances of 'complex' and 'complex'

isinstance(3+4j, complex)           # True
int(3+4j)                           # TypeError - complex has no ordering/truncation to int
float(3+4j)                         # TypeError, likewise

str(3+4j); f"{a}"; [3+4j, 1+2j]     # str()/repr()/f-string/container usage all match CPython's formatting
{3+4j: "x"}                         # hashable - usable as a dict key

(3+4j) // 2                         # TypeError - // and % are not defined for complex
hash(3+4j) == hash(3+4j)            # True; hash(3+0j) == hash(3) - matches CPython's numeric-tower rule
```

`complex` is a genuine third numeric type alongside `int`/`float` (backed
by two C++ `double`s, matching CPython's own C-`double`-pair
representation), fully wired into the dynamic dispatch, arithmetic
promotion, `isinstance`/`type()`, hashing, and constructor machinery.
Complex power (including large integral BigInt exponents) and division
boundaries are differentially tested against CPython 3.15.2; 3.15's
`ZeroDivisionError` messages are `zero to a negative or complex power` and
`division by zero`. Earlier releases use different wording, so the general
fixture asserts exception types and `examples/python315_complex_error_messages.py`
checks the 3.15 messages. CPython 3.15 deprecation warnings for
`complex(real, imag)` with a complex argument are not emitted by the
transpiler; the differential runner suppresses `DeprecationWarning` only.
Unary `-`/`+`
on a complex value (and on any custom class defining `__neg__`/`__pos__`)
correctly preserves IEEE signed-zero and dispatches to the right dunder,
rather than being synthesized as `0 - x` (which would both flip `-0.0`
signs incorrectly and wrongly call `__rsub__` instead of `__neg__` on a
custom object - a real, pre-existing bug fixed as part of this work).
There is no ordering (`<`/`<=`/`>`/`>=`) between complex numbers, matching
CPython's `TypeError` exactly, and no `//`/`%`, also matching CPython.

### 8.16 `async def` / `await` (asyncio) — **Tier: REAL CONCURRENCY, CORE VERIFIED**

`async def` compiles to a genuine, lazily-suspending **C++20 coroutine**
(mirroring exactly how a `yield`-based generator already compiles to a
true lazy coroutine — see section 10's "true lazy coroutines" entry) —
**not** an eagerly-run synchronous function in disguise, and not a fake/
cooperative-in-name-only shim. A real `await EXPR` lowers to a real
`co_await pyrt::awaitAsync(EXPR)`, which genuinely suspends the calling
coroutine's execution and returns control to a small native event loop
(`pyrt::EventLoop`, in `runtime/pyrt.hpp`) until the awaited thing
completes — exactly the mechanism real `asyncio` itself uses, just with a
far smaller feature set.

**Verified, not just claimed**: the following is the actual recorded
output of a transpiled-and-compiled `asyncio.gather` program running
three workers that each do `await asyncio.sleep(delay)` for 0.3s/0.1s/0.2s
respectively:

```
A start
B start
C start
B done
C done
A done
results: ['A-result', 'B-result', 'C-result']
```

All three workers start immediately (not one-after-another), they finish
in **delay order** rather than launch order, and the real wall-clock time
for the whole program is **~0.3s** (`max(0.3, 0.1, 0.2)`), not ~0.6s
(`0.3 + 0.1 + 0.2`) — the actual signature of genuine overlapped
execution, not sequential awaiting dressed up to look concurrent. This is
re-verified by `examples/async_await.py`, which additionally exercises
`async with` (`__aenter__`/`__aexit__`, including the exception path),
`async for` (`__aiter__`/`__anext__`/`StopAsyncIteration`), and
`asyncio.create_task`, and whose output is confirmed byte-for-byte
identical to real CPython 3.13 by `tests/run_tests.sh`.

**Implemented**:
- `async def` functions, `await EXPR` (anywhere a real C++ `co_await` can
  legally go — see the disclosed narrowing below for the handful of
  positions where it can't, and what happens there instead).
- `async with` (`__aenter__`/`__aexit__`), including awaiting inside the
  exception-handling path (this specifically required a dedicated codegen
  fix — see the `emitTry` narrowing below).
- `async for` (`__aiter__`/`__anext__`/`StopAsyncIteration`).
- `asyncio.run`, `asyncio.sleep`, `asyncio.gather`, `asyncio.wait_for`,
  `asyncio.create_task`/`ensure_future`, `asyncio.Task`/`Future` (backed
  by the same native `NativeAwaitable`/event-loop machinery as everything
  else `await` can suspend on — see `runtime/pyrt.hpp`'s async-engine
  block, inserted after `makeGenIterator`).
- `raise`/`try`/`except` inside an `async def` body, including awaiting
  from within an `except` clause's body (e.g. `async with`'s own
  `__aexit__`-on-exception call) — see the `emitTry` narrowing below for
  why this needed its own fix.

**Disclosed narrowings** (real, current gaps — not hidden):
- A real C++ coroutine cannot `co_await` directly inside a `catch`
  handler (`[expr.await]` forbids it outright — "await expressions are
  not permitted in handlers"). `emitTry` (the `try`/`except` codegen)
  handles this by, whenever it's emitting code for a `try` inside an
  `async def` body, copying the caught exception out of the C++ `catch`
  handler into an ordinary local *before* running any `except` clause's
  body — so the clause body (which may freely `await`) always executes
  as a plain `if` block after the `catch` has already closed, not inside
  it. This is observably identical to the non-async codegen in every
  other respect (same matching order, same `else:`/`finally:` timing,
  same re-raise behavior) and is applied uniformly to every `try` inside
  an async body that has at least one `except` clause (not only ones
  provably containing `await`), so it's one simple, uniformly-correct
  rule rather than a narrower pattern-matched special case.
- A large fraction of this engine's generic expression codegen
  (argument-vector construction for method calls, among others) wraps
  sub-expression evaluation in an immediately-invoked C++ lambda purely
  to guarantee left-to-right evaluation order — and `co_await` can never
  legally appear inside such a lambda (it would have to become a
  coroutine itself, which isn't even the right semantics). A dedicated
  AST pre-pass, `hoistAwaitsInStmts`/`hoistAwaitsInExpr` (runs immediately
  after the existing lambda-hoisting pre-pass, before scope/type
  analysis), rewrites every `await EXPR` nested inside a larger
  expression (a call argument, a binary/compare operand, a list/dict
  element, an f-string interpolation, etc.) into its own preceding
  `__awaitN = await EXPR` statement, leaving a plain variable reference
  in its original place — so by the time codegen runs, every remaining
  `await` is the entire value of a simple assignment statement, a
  position that was never wrapped in an IIFE to begin with. Three
  positions where Python's real evaluation semantics make this rewrite
  unsafe are instead rejected with an honest compile-time diagnostic
  rather than silently mishandled: `await` on the short-circuited side of
  `and`/`or`, `await` in either value-branch of a ternary (`x if await
  cond_is_false else await y`-shaped code — only one branch actually runs,
  but hoisting would run both), and `await` anywhere inside a list/set/
  dict comprehension or generator expression's clauses (which desugar
  into a hidden loop the hoist can't see through). `await` in a `while`
  loop's own condition is rejected for the same reason (hoisting would
  only evaluate it once, before the loop, instead of every iteration).
  None of these four are exercised by `examples/async_await.py` or any
  other example today — real-world `async def` code essentially never
  needs `await` in exactly these spots — but they are reported, not
  silently miscompiled, if ever written.
- `asyncio`'s own surface is still a small subset of the real module:
  no `asyncio.Lock`/`Semaphore`/`Event`/`Queue`, no `loop.run_in_executor`,
  no real cancellation propagation across a whole task tree, no
  `asyncio.timeout()` context manager. `time`, `threading`, and
  `multiprocessing` have no shim at all yet (Part V's threading/
  multiprocessing/GIL work is tracked separately and hasn't started).
- Async iteration was initially eager, but the later iterator pass removed
  that limitation. `async for` and async comprehensions now obtain an
  async iterator once and await one `__anext__` result per body pass, so
  `break` and observable pull counts are incremental. The persistent
  CPython 3.13.18 differential fixture is
  `examples/async_iterator_laziness.py`; broad stress coverage of complex
  task interleavings/cancellation remains a separate async-runtime concern.
- Only the "core" concurrency path above (coroutine suspension/resumption
  via `sleep`/`gather`/`wait_for`/tasks) has a dedicated interleaving
  proof like the one shown above; broader stress/edge-case coverage
  (many concurrent tasks, exceptions propagating through `gather`,
  cancellation under load) has not yet been exercised as thoroughly as
  the rest of this document's "every construct has a passing example"
  standard — treat this section's Tier label as "the engine genuinely
  does real concurrency, confirmed" rather than "every corner of
  `asyncio` is covered."

### 8.17 Generators, async generators, and yield expressions

Synchronous generator functions are lazy C++20 coroutines, returned as
pull-based iterator values. Creating one does not execute its body; each
`next()`/`for` pull resumes it only until its next yield. Ordinary `yield`
and supported `yield from` expressions are lowered into ordered suspension
statements so they can be used in broader expression positions without
placing `co_yield` inside a generated C++ expression lambda. The
CPython-differential fixtures cover yield values in arithmetic,
boolean/ternary/chained-comparison expressions, function arguments,
f-strings, comprehensions' leftmost iterable, subscript indices,
assignment/attribute/slice targets, augmented assignment, `assert`,
`if`/`while` conditions, `for` iterables, nested-definition defaults,
decorators, `with` context expressions, match guards, and
`raise ... from ...` causes. Yields inside `except` suites are emitted after
the C++ handler closes, avoiding C++'s prohibition on coroutine suspension
inside a `catch` handler while preserving Python's clause behavior.

A generator's `.send(value)` is supported: the sent value becomes the
result of the suspended ordinary `yield` expression. Sending a non-`None`
value before the first yield is rejected like CPython. The focused fixtures
are `examples/yield_expression_semantics.py`,
`examples/yield_expression_positions.py`,
`examples/yield_definition_contexts.py`, and
`examples/while_yield_expression.py`.

An `async def` containing `yield` creates a lazy async-generator object.
`await generator.__anext__()` and `await generator.asend(value)` resume it
incrementally; `async for` also awaits one item at a time. Its body is
idle until the first request, and `await` may suspend between yields. The
CPython 3.15.2 differential fixtures are
`examples/async_generator_laziness.py` and
`examples/async_generator_yield_expression.py`.

**Post-feature validation against the pinned CPython 3.15.2 oracle:** all
123 root-level differential fixtures passed (0 failed, 0 skipped), including
the new async-generator and yield-position regressions. The Unicode-identifier
and source-encoding helper tests, all 23 `sys.exit` boundary cases, and the
native ctypes FFI differential also passed. This is the post-feature result;
the earlier 117-fixture count was only a pre-feature baseline.

**Current generator narrowings:** `yield from` is lowered lazily and its
`StopIteration.value` can feed the supported expression-result positions
(including the nested arithmetic case in `yield_expression_semantics.py`),
but its pull-based delegation does not forward `.send()` values to the
delegate. `.throw()`/`.close()` and async-generator `.athrow()`/`.aclose()`
are not implemented, and abandoning a suspended generator does not inject
`GeneratorExit` or run Python-level close cleanup. Unsupported expression
contexts still receive a compiler diagnostic rather than emitting an
unlowered `co_yield`. Generator expressions (section 8.8) are also lazy
one-shot iterators; their returned `generator` objects share the unsupported
`.throw()`/`.close()` and `GeneratorExit` cleanup limitations.

---

## 9. Scope & honest limitations

PyToCp-Piler implements a substantial range of Python language features
with a native C++ runtime, but it does not implement the full Python language
or standard library. This section distinguishes supported behavior from
known semantic narrowings, runtime gaps, and areas outside the project's
current scope. Constructs the compiler recognizes as unsupported are meant
to receive a file/line/column diagnostic; some documented narrowings can
still compile and differ from CPython, so passing examples must not be read
as a blanket compatibility guarantee. Known narrowings:

1. **Hosted runtime, static CRT linking only** — the generated binary links
   the normal C/C++ runtime (via `runtime/pyrt.hpp`); it is not a
   freestanding/CRT-free binary.
2. ~~Functions are not first-class values~~ — **fixed**: `g = f`, storing
   functions in a list/dict, returning one from another function, and
   `lambda` (anonymous functions with defaults/`*args`/`**kwargs`/closures/
   recursion) are all supported, calling through any dynamic value via a
   runtime dispatch helper (`TypeError: '...' object is not callable` if
   it isn't one). This never touches the much faster direct-call path used
   when the callee is a statically-known function name - only truly
   dynamic callees pay for the dispatch. See `examples/lambda.py` and
   `examples/map_filter.py`, and section 8.5.
3. **Definition-time default evaluation — core behavior fixed.** Each
   supported plain module-level `def` now evaluates defaults once, in
   parameter order, when execution reaches the definition; nested `def`s and
   lambdas already freeze defaults when each closure instance is created.
   Mutable default objects are shared across calls, and a failed evaluation
   does not partially commit a new set of defaults. Verified against CPython
   by `examples/top_level_default_semantics.py` and
   `examples/comprehension_lambda_freshness.py`. This closes the evaluation-
   timing gap; it does not claim CPython's full function-object introspection
   or mutation surface.
4. **FIXED for ordinary function locals and tracked module bindings.**
   Every ordinary function-local gets a companion `bool __ub_<name>` flag,
   set `true` by writes and checked by reads through `pyrt::requireBound`;
   a premature local read raises CPython-compatible `UnboundLocalError`.
   Statically-known module variables have a separate
   `pyrt_global_bound_<name>` flag: C++ storage is hoisted, but the flag is
   set only when the binding statement executes, and reads go through
   `pyrt::requireGlobalBound` to raise `NameError` before binding and after
   `del`. Function-level `global x` reads/writes/deletes use that same module
   flag. Both paths cover assignments, destructuring, chained and augmented
   assignment, loop/comprehension targets, and walrus writes where those
   names are represented by tracked storage. See
   `examples/unbound_local_error.py` and `examples/module_global_binding.py`.
   The latter tests module-level and function reads before assignment,
   including an explicitly `global`-declared read, global writes, module/global
   deletion (including delete-before-bind), and rebinding against CPython 3.15.2.
   The 101-example differential corpus passed against CPython 3.15.2 in
   sequential batches after this change; the expanded module-global fixture
   was re-run separately and passed.
   **Remaining binding-state gaps:** (a) `nonlocal` closure flags are not
   shared across nested function frames; (b) a function-local nested `def`'s
   own `Closure` cell is not tracked; (c) plain direct top-level `def` names
   and lowered class names use special static representations rather than
   module-variable storage, so their early-binding behavior still needs
   separate implementation; (d) names never declared anywhere in the
   transpilable source are generally diagnosed during transpilation rather
   than producing a runtime `NameError`; (e) real Python's implicit
   "`except ... as e:` unbinds `e` again once the clause ends" behavior is
   not modeled (a later read of `e` is not re-flagged unbound).
5. Function parameters and return values normally use the dynamic
   `pyrt::Val` representation. Eligible top-level functions may also get a
   specialized `double`/`bool` overload when whole-program call-site and
   return-kind analysis proves the supported shape. A narrower guarded
   int64 body may be emitted for proven integer-only shapes; values outside
   int64 or checked arithmetic overflow fall back to the generic function.
   Functions that rebind a parameter stay on the generic path so Python's
   dynamic reassignment semantics are preserved. The ordinary Python `int`
   semantics remain arbitrary-precision; inference uncertainty can miss an
   optimization but does not narrow them.
6. `range(...)`-based `for` loops and range-based comprehensions use a
   specialized BigInt-counter loop to avoid constructing a general iterator
   for each element. The counter still uses arbitrary-precision integer
   operations; iterating a `list`/`dict`/`set`/`str` uses the general
   container-iteration path.
7. List/dict/set comprehensions and generator expressions are supported
   (see section 8.8 and section 10 below). Each eager comprehension now has
   an isolated target scope; the first iterable runs in the enclosing scope,
   while body walruses still bind to the nearest real function/module scope.
   Generator expressions use their own implicit scope and remain lazy,
   one-shot iterators. Nested eager comprehensions have separate scopes too.
   Async generator expressions remain unsupported. Generator functions
   (`yield`), custom iterators, and built-in iterator producers are also lazy
   and pull-based; see sections 8.10 and 8.17.
8. ~~No `try`/`except`/`raise`~~ — **fixed**: `try`/`except`/`else`/
   `finally`, bare/multi-type/`as`-binding `except`, and `raise`/bare
   `raise` (re-raise) are all supported, matching CPython's exact catching/
   ordering/`finally`-always-runs-once semantics (see section 8.3). A
   runtime error that's genuinely never caught (either because no `try`
   wraps it, or no `except` clause matches) still prints a message to
   stderr and terminates with exit code 1, but omits CPython's multi-line
   traceback (it prints one `Type: message` line). `match`/`case`,
   `with`/context managers, generator functions, `async`/`await`, and
   `except*` are implemented, each with the detailed narrowings in sections
   8.3, 8.13, 8.14, 8.16, and 8.17. Custom exception classes still do not use
   the normal class identity/MRO for raise/catch; exception-group splitting
   is partial. Imports support flat modules but not package/dotted module
   resolution or automatic per-module namespaces (section 8.12).
9. Built and tested against g++ 14.2.0 (Debian); any C++23-conformant
   compiler should work but hasn't all been verified.
10. Call-site argument-unpacking (`f(*args)`/`f(**kwargs)`) is supported
    for user-defined functions, dynamic/first-class callees, methods, and
    `print()`; most other builtins (for example `len(*args)`) still lack
    the generic spread-call path.

---

## 10. Recently closed gaps (changelog of fixes)

This section is a running changelog of real gaps found and fixed, kept so
there's a complete record of what used to not work and how it was closed.
(For the current, still-open gaps, see section 11.)

- **Top-level default values and CPython 3.15.2 bytes-search error text:**
  plain direct module-level `def` defaults are now evaluated once, in
  parameter order, at the definition's execution point. Generated code
  stages all values before committing them to persistent module slots, so a
  failing default expression cannot partially replace the stored defaults;
  mutable defaults retain shared-object behavior. The new
  `examples/top_level_default_semantics.py` differential fixture covers
  evaluation timing, mutable identity, changed globals, explicit overrides,
  and left-to-right side effects. A full run against the pinned CPython
  3.15.2 oracle found one additional bytes `find()` boundary-message
  difference; `bytesSearchBound` now matches 3.15.2, and `bytes_test.py`
  passes on rerun. This is not a claim of full CPython compatibility; see
  sections 9 and 11 for remaining gaps.
- **`sys` module shim, real `sys.exit()` process-exit semantics, dynamic
  `print(..., file=<runtime-chosen stream>)` dispatch, the Ellipsis
  (`...`) literal, nested/conditional `import`, cross-module `__all__`
  collisions, several real-world literal/grammar gaps, and a
  whole-program type-inference ordering bug — all found and fixed while
  transpiling genuine, unmodified CPython 3.13 stdlib modules
  end-to-end** (continuation of the full-Python-syntax-coverage push):
  - `sys.stdout`/`sys.stderr` (including non-literal `file=` values -
    `print(x, file=some_variable)` now dynamically dispatches via a new
    `pyrt::printToFile` that calls the target object's own `.write()`),
    `sys.exit(code)` (int/`None`/string forms, real process exit code,
    fully catchable as `SystemExit`), `sys.argv`/`sys.path`/
    `sys.platform`/`sys.version`/`sys.version_info`/`sys.maxsize`/
    `sys.byteorder`. This directly unblocked `abc.py`, `os.py`,
    `functools.py`, `statistics.py`, `fractions.py`, `uuid.py`,
    `threading.py`, and `queue.py`, none of which could previously get
    past their own very first `print(..., file=...)` call.
  - **Ellipsis literal (`...`)**: new `Ellipsis` lexer token (three
    consecutive dots), new `ExprKind::EllipsisLit`, and a
    `pyrt::Val::ellipsis()` runtime singleton (a `K::Object` instance
    with class name `"<ellipsis>"`, so `type(...)` correctly prints
    `<class 'ellipsis'>` via the same "internal pseudo-class" angle-
    bracket convention `pyrt::typeOf` already used elsewhere, rather than
    the usual `__main__.`-prefixed user-class form). `... is ...` is
    `True` for free, via the engine's existing generic `K::Object`
    identity machinery. Unblocks every file that does `type(...)` for an
    `EllipsisType` sentinel (e.g. `_collections_abc.py`, transitively
    `random.py`, `copy.py`, `os.py`, `statistics.py`, `uuid.py`,
    `queue.py`). ~~The bare NAME `Ellipsis` (as opposed to the `...`
    literal token) was not resolvable~~ — **FIXED**: a direct `Ellipsis`
    name reference (`print(Ellipsis)`, `x = Ellipsis`, `Ellipsis is ...`)
    now resolves to the exact same `pyrt::Val::ellipsis()` singleton the
    `...` literal itself produces, matching real Python's complete
    interchangeability of the two spellings - see
    `examples/ellipsis_name.py`.
  - **`__all__` cross-module collisions**: this engine flattens every
    transitively-imported module's top-level names into one global
    namespace (no automatic per-module namespacing - a disclosed,
    permanent architectural choice, not a bug). Since nearly every real
    stdlib module defines its own `__all__ = [...]` export list, importing
    two or more of them used to hard-fail with a collision diagnostic for
    every single pair. `__all__` assignments from a module other than the
    main program are now simply dropped (never emitted as a global, never
    registered as an owned top-level name) - it's pure export-list
    metadata that ordinary code never reads programmatically, and
    `from module import *` already works without consulting it. A
    genuine collision between two *other*, different top-level symbol
    names across modules is unchanged (still a hard compile error - no
    automatic renaming is attempted for those).
  - **Nested/conditional `import`**: `import`/`from ... import` is no
    longer restricted to a file's own literal top level - it's now
    supported inside a function body, and inside `if`/`for`/`while`/
    `try`/`with`/`match` at any nesting depth (including inside those
    nested inside a function). A module's own def/class/init-function
    statements are still always hoisted to the generated program's real
    top level (this engine's flattened-namespace architecture is
    unchanged), but the init-function *call* is now spliced in exactly
    where the `import` statement itself appeared, so side effects run at
    the correct control-flow point. The per-module init function is now
    internally idempotent (a plain module-level boolean guard flag, using
    the pre-existing `global`-statement machinery - no new runtime
    concept), matching CPython's own `sys.modules`-cache semantics: the
    *first* time a module is imported (from however many different call
    sites, conditionally or not) runs its top-level code; every later
    import of the same module is a cheap no-op. An import nested directly
    inside a function body binds an ordinary function-local name (no
    special registration needed - ordinary local-variable codegen already
    handles it); one nested inside a top-level (non-function) conditional/
    loop/try/with/match binds a real top-level/global name, going through
    the same collision-registry path a literal unindented import already
    did. (`collectOwnTopLevelNames` was also generalized to recurse into
    `if`/`for`/`while`/`try`/`with`/`match` bodies at a module's own top
    level, matching real Python scoping - these never introduce a new
    scope, only `def`/`class` do - which was needed for a nested import's
    forwarded `from X import a as b` binding to be recognized as a real
    module global.) This unblocks the extremely common
    `try: import cModule except ImportError: import pyModule as cModule`
    and lazy/optional-dependency `import` patterns throughout the stdlib
    (`decimal.py`, `hashlib.py`, `functools.py`, etc. - though several of
    those are still separately blocked by other, unrelated gaps, like
    missing `_hashlib`/`_sha1`/`_pydecimal`-transitive native shims).
  - **Leading-dot float literals** (`.05`, `.5e3`) - CPython allows the
    integer part before the decimal point to be omitted entirely (seen in
    CPython's own `subprocess.py`: `min(delay * 2, remaining, .05)`); the
    lexer previously only recognized this shape once already inside a
    number (e.g. `3.5`), never as the first character of a new token.
  - **Bare-tuple `for` loop iterables** (`for x in a, b, c:`, no
    parentheses) - CPython's real grammar for a `for` statement's
    iterable is a comma-separated `starred_list` (implicitly a tuple when
    more than one item), not a single expression; seen in CPython's own
    `_pydecimal.py`: `for exception in Underflow, Subnormal, Inexact,
    Rounded, Clamped:`.
  - **Chained assignment combined with tuple/list-unpacking** on either
    side of the chain - both `a = b, c = value` (a tuple as a non-final
    chained target) and, importantly, the primary-target form seen in
    CPython's own `heapq.py`: `value, order, next = s = h[0]` (a plain
    tuple-unpack target chained with one extra simple-name target). Both
    now destructure correctly via a new `Stmt::ChainedTarget::
    isNestedUnpack` field reusing the existing generic
    `emitAssignTargetDestructure` machinery.
  - **Single-element tuple-unpack target** (`a, = value`, e.g. `a, =
    (99,)`) - CPython requires the right-hand side be an exactly-1-element
    iterable and binds `a` to that one element; this one specific shape
    (exactly one bare-name target, but *with* a trailing comma) used to
    fall through every existing assignment-parsing fast path untouched,
    leaving the trailing `,` unconsumed and producing a confusing
    "unexpected ',' at end of statement" error.
  - **Base class that's a call expression** (e.g. CPython's own
    `tokenize.py`: `class TokenInfo(collections.namedtuple('TokenInfo',
    '...')):`) - genuinely incompatible with this engine's compile-time,
    by-name class/MRO resolution (there's no runtime "class object" value
    a call could even produce to resolve against), and previously
    produced a confusing generic "expected ')' but found '('" parse
    error. Now produces a clear, specific diagnostic naming the actual
    problem, per the standing "never silently miscompile - always a
    hard, honest diagnostic" rule.
  - **Whole-program type-inference ordering bug (silent miscompile,
    found and fixed)**: a variable assigned a user function's result in
    one branch and a plain literal of a *different* kind in another
    (e.g. `if cond: x = some_float_returning_fn() else: x = -1`) could
    get its native storage kind permanently locked onto just the
    literal's kind, silently truncating the function's real (float)
    result once stored - because the whole-program fast-path pass
    (`computeFastPaths`, which decides whether a user function gets a
    specialized native-returning `_fast` C++ overload) runs *after* the
    per-scope variable-kind fixed point, so a not-yet-resolved function
    call was seen as the kind-merge *identity element* (deliberately, for
    self/mutually-recursive functions' own direct return expressions -
    see `mergeKind`'s doc comment) rather than as "could be anything,
    don't finalize yet". Two-part fix, both required: (1) variable-kind
    inference now re-runs once more after `computeFastPaths` completes,
    so every function's true resolved return kind is available when
    deciding a variable's final merged kind; (2) `computeFastPaths`
    itself now re-examines (and can *retract*, never just permanently
    lock in) a candidate function's own eligibility every round, re-
    running that function's own local-variable-kind inference each time,
    since a local variable mediating between two differently-kinded
    branches (one of them a call to a function that resolves only in a
    *later* round) needs the same late-resolution treatment the direct-
    return-expression case already had. Both fixes are provably
    terminating (kinds only ever widen towards `Dynamic`, never narrow
    back - the existing bounded round-count caps were already relying on
    exactly this monotonicity for the self/mutual-recursion case this
    bug sat right next to). Verified via two new regression tests
    (module-level and function-local variants) byte-for-byte against
    CPython; full suite re-run clean with zero regressions after the
    fix (56/56, including the 2 new tests this entry added).
  - New permanent regression tests: `examples/syntax_gap_batch2.py`
    (Ellipsis, leading-dot floats, bare-tuple `for`, chained+nested-unpack
    assignment, single-element tuple target, nested import inside a
    function and inside a top-level conditional/loop) and
    `examples/mixed_kind_branch_inference.py` (the type-inference
    ordering fix, both module-level and function-local). Full suite:
    56/56 passing, byte-for-byte vs CPython 3.13.
- **Multi-argument exceptions and type-preserving `.args` (second
  follow-up fix, same session)**: `raise SomeExc(a, b, c)` (any arity,
  not just 0 or 1) previously hard-errored at compile time, and even the
  single-argument case silently lost the argument's real type -
  `ValueError(5).args[0]` returned the *string* `"5"`, not the integer
  `5`, because the whole exception machinery flattened every constructor
  argument into one pre-formatted display string instead of keeping the
  real `Val`s around. Root cause: `PyException` (the C++ exception type
  every `raise`/internal runtime error funnels through) and the
  `K::Exception` `Val` representation it round-trips through only ever
  stored a single `std::string message` - there was no real argument
  list anywhere to recover a type from, and `emitRaise` rejected more
  than one constructor argument outright rather than trying to flatten
  several into that one string. Fixed by giving `PyException` a REAL
  argument list - `std::shared_ptr<std::vector<Val>> args` (a
  `shared_ptr` specifically so it can still be declared textually above
  `Val`'s own full definition, which only matters at the C++ level) -
  and a single funnel-through constructor, `pyrt::makeRaisedExc(type,
  args, cause)`, that computes CPython's exact `str()`/`repr()` display
  text from the real argument list (`excStrFromArgs`: zero args -> `""`;
  exactly one -> `str(args[0])`, except `KeyError`, which uses
  `repr(args[0])` - its one real quirk; two or more -> `repr()` of the
  whole tuple, e.g. `"(1, 2)"`, for every exception type including
  `KeyError`, matching CPython's actual `KeyError.__str__` override
  exactly, which only special-cases the one-argument case). `emitRaise`
  now evaluates every positional constructor argument into a real
  `pyrt::Val` and passes the whole list through, instead of rejecting
  anything past the first; the `raise e` re-raise-a-caught-exception path
  and the internal runtime `KeyError` raise sites (`dict[missing_key]`,
  `dict.pop`/`del dict[key]`, `set.remove`, `EnumClass['BADNAME']`, a
  missing `str.format(**kwargs)` key) were all switched to carry the
  real key/argument `Val` through too (a new `pyrt::pyErrorKeyError(key)`
  helper for the latter group) rather than a pre-rendered `repr(key)`
  string - fixing a related latent double-quoting bug this change
  surfaced (`KeyError('x')` was round-tripping through `repr()` a second
  time into the wrong `KeyError("'x'")`). `.args`, `str(e)`, and
  `repr(e)` on a caught exception now all read from this same real
  argument list (via a new `pyrt::excArgsOf`/`Val::dict["args"]`
  mechanism, mirroring how `__cause__`/`__context__` were already
  stored), and exception chaining (`raise X from Y`, `e.__cause__`)
  correctly carries the full real argument list through every link of
  the chain. Verified byte-for-byte against CPython for: multi-argument
  user-defined exception subclasses, re-raising a multi-argument caught
  exception (`except E as e: raise`), zero-argument exceptions,
  exception chaining with a multi-argument cause, and every one of the
  internal-runtime `KeyError` sites above (dict/set/EnumClass/
  str.format) - all in the new permanent regression test
  `examples/exception_args_tuple.py`. Full suite re-run clean, no
  regressions, 57/57 (was 56/56 before this test file was added).

- **Exception types usable as ordinary VALUES, not just in `raise`
  position (third follow-up fix, same session)**: `e = ValueError("x")`
  (constructing an exception without immediately raising it),
  `[ValueError("a"), TypeError("b")]` (storing several in a collection -
  real code does this e.g. to build an `ExceptionGroup`), and
  `isinstance(e, ValueError)` / `isinstance(e, (ValueError, TypeError))`
  (checking a caught exception's type, including against a custom
  `class Foo(Exception): ...` name) all previously hard-failed with
  `name 'ValueError' is not defined` or a rejected-2nd-argument
  diagnostic - every exception type name was only ever recognized inside
  the one special `raise ExcType(...)` statement shape (via
  `isRaisableName`), nowhere else. Fixed by: (1) a new
  `pyrt::constructExcVal(type, args)`
  runtime helper (built by reusing `makeRaisedExc` + `excToVal` without
  ever actually throwing/catching) that `emitCall` now dispatches to
  whenever a bare `Name(...)` call's callee is a raisable exception type
  name used as an ordinary expression (gated by the same `isRaisableName`
  check `raise` uses, so the two stay in agreement on which names are
  real exception types); (2) a bare, uncalled exception-type-name
  reference (`t = ValueError`) now evaluates to a `pyrt::Val::type_(...)`
  value, exactly like a bare user-class name already did, using the
  un-prefixed bare name for a real builtin (`"ValueError"`, matching
  `type(someCaughtException)`'s own existing un-prefixed
  `K::Exception`-branch rendering) versus the usual `"__main__.Name"`
  form for a custom exception class; (3) `isinstance()`'s 2nd-argument
  handling gained a third recognized shape (real builtin exception name
  or custom exception-class name) alongside the existing builtin-type-
  keyword and user-class-name shapes, compiling to a runtime
  `pyrt::excIsA(actual, want)` check - the exact same exception-hierarchy
  table `except Type:` clauses already consult, so `isinstance` and
  `except` necessarily agree on every subclass relationship. Verified
  byte-for-byte against CPython: constructing then separately raising a
  stored exception value, iterating/`repr()`-ing a list of mixed
  exception values, `isinstance()` true/false cases against both a
  builtin and a custom exception type (including transitively through
  `Exception`), and catching a custom exception that was raised via a
  previously-constructed variable - all in the new permanent regression
  test `examples/exception_as_value.py`. (The underlying real
  `ExceptionGroup`/`except*` partial-group-splitting semantics remain a
  separate, pre-existing, already-disclosed narrowing - see section 11 -
  unrelated to and unaffected by this fix, which only unblocked
  constructing/comparing exception VALUES in general code.) Full suite
  re-run clean, no regressions.

- **Full operator-overloading dunder protocol added** (second batch of the
  "Master Engineering Directive" Python 3.15.2-compatibility push - entry
  point chosen because it unblocks several other items: `__iter__`/
  `__next__` backs `iter`/`next`/`for`-over-custom-objects, `__contains__`
  backs `in`, `__call__` backs `callable()`). Added to `runtime/pyrt.hpp`'s
  core operator dispatch (`valEq`, `valHash`, `Val::truthy`, `lenOf`,
  `opAdd`/`opSub`/`opMul`/`opDiv`/`opFloorDiv`/`opMod`/`opPow` + new
  `opMatMul`, new `opLt`/`opLe`/`opGt`/`opGe`, `containsVal`, `getItem`/
  `setItem`, `callVal`, `iterableToList`) without touching the existing
  `ClassInfo`/`classRegistry()` single-inheritance infrastructure at all -
  every dunder is just an ordinary method looked up by its exact name via
  the already-existing `findMethod`, exactly like `__str__`/`__repr__`
  already worked. New builtins `iter()`/`next()`/`callable()` (section
  8.10); new `@`/`@=` matrix-multiplication operator end-to-end (new
  lexer `AtEq` token, `parseTerm` precedence, `opMatMul` dunder dispatch -
  section 8.2). `min`/`max`/`.sort()`/`sorted()` internally switched from
  the old single `cmpOrdered` to the new dunder-aware `opLt`/`opGt`, so a
  class's `__lt__`/`__gt__` is now consulted by every sorting/min/max
  builtin too, not just raw `<`/`>`. See section 8.11.1 for the full
  per-dunder table and current iterator notes. The initial eager-only custom
  iteration limitation was fixed in a later pass: custom iterators are now
  pulled one item at a time, with legacy `__getitem__` sequence iteration
  covered in `examples/live_iterator_semantics.py`. See also
  `examples/dunder_protocol.py` for the differential regression covering
  the dunder hooks.
  - **Bug found and fixed in the same pass** (adversarial testing, found
    while stress-testing the new `callable()`/dynamic-call machinery, not
    itself part of the dunder-protocol feature): calling a plain variable
    that the type-inference pass had proven was a native-typed value
    (e.g. `x = 5; x()`) failed to even **compile** the generated C++ -
    `pyrt::callVal` always takes a `pyrt::Val const&`, but the call site
    passed the raw native `std::int64_t` straight through uninitialized.
    This was a pre-existing latent gap in `emitCall`'s "callee is a plain
    local variable" path (not a regression from this batch's own changes)
    - loud (a g++ compile error, never a silent wrong answer) but still a
    real gap, since real Python raises a normal catchable `TypeError:
    'int' object is not callable` for this instead of refusing to run at
    all. Fixed by unconditionally wrapping the callee in `pyrt::toVal(...)`
    (a no-op identity conversion when it's already a `Val`, and the
    correct native-to-`Val` conversion when it isn't) before passing it to
    `callVal`. Verified against CPython byte-for-byte.
  - Full regression suite after this batch: 44/44 (was 43/43; +1 new
    differential test file, 0 regressions).

- **`with` statement, `match` statement, and `@staticmethod`/`@classmethod`
  added** (first batch of the "Master Engineering Directive" Python
  3.15.2-compatibility push). Full grammar for both statements parses to
  a dedicated AST (`Pattern`/`MatchCase`/`WithItem` in `include/pytocppiler/ast.hpp`);
  both are then fully eliminated from the program by a new whole-program
  compile-time rewrite pass, `Codegen::lowerWithAndMatch` (runs right
  after class-lowering, before any scope/codegen pass), into ordinary
  `try`/`if`/`Assign` nodes - no new runtime machinery for either
  feature. **Tier: FULLY IMPLEMENTED AND TESTED** for both statements -
  see sections 8.13/8.14 for the complete writeups, disclosed narrowings,
  and differential (byte-for-byte CPython 3.13-verified) test files
  (`examples/with_stmt.py`, `examples/match_stmt.py`).
  `@staticmethod`/`@classmethod` wired end-to-end (parser already
  accepted decorators generically; `lowerOneClass` now recognizes exactly
  these two bare decorator names instead of rejecting all method
  decorators; `pyrt::methodCall`'s existing-but-previously-unwired
  `ClassInfo::staticMethods`/`classMethods` runtime dispatch logic is now
  actually populated and exercised). **Tier: IMPLEMENTED WITH DOCUMENTED
  LIMITATIONS** - see section 8.11's updated bullet for the exact,
  disclosed `@classmethod` narrowing (`cls` is a plain string, not a real
  class/type object).
  - **Two real bugs found and fixed by differential testing during this
    batch** (both would otherwise have been silent/wrong-answer bugs,
    violating the project's "never silently miscompile" rule if shipped
    un-caught): (1) `match`'s per-case fallthrough chaining initially
    inferred "this case always matches, stop chaining" purely from
    whether its compiled form was a lone top-level `If` - which silently
    discarded every `case` after the first one that combined a
    capture/wildcard pattern with a bind or a guard (caught by
    `examples/match_stmt.py` failing on its very first non-trivial case);
    fixed by switching to an explicit `__wmMatched` boolean flag checked
    before every case, independent of compiled-statement shape (and the
    same fix applied to `or`-pattern alternation internally, which had
    the identical latent flaw). (2) `@classmethod`'s `cls` was bound to
    the class that *textually defines* the method (`owner`, from the
    base-chain walk) instead of the receiver's actual runtime class,
    breaking polymorphic dispatch through a subclass that inherits
    (without overriding) a classmethod - caught by
    `examples/known_limitations/classmethod_sanity.py`; fixed in
    `pyrt::methodCall` to bind `cls` to `recv.className()` instead.
  - Also fixed, found incidentally while chasing an unrelated build
    failure: a stale 2-argument forward declaration of
    `pyrt::findMethod` in `runtime/pyrt.hpp` conflicting with its real
    3-argument (default-valued) definition, making every call site
    ambiguous and failing the *entire* runtime header to compile (all 39
    then-existing regression tests failed to build, not just a new one) -
    fixed by making the forward declaration's signature match exactly.
  - Also smoke-tested (previously implemented but never actually
    verified against CPython) during this batch: starred-expression
    unpacking in list/tuple/set displays (`[*a, b]`, `(*a, *b)`, `{*a,
    *b}`) and dict `**`-unpacking (`{**a, **b, 'k': v}`, including
    "last value wins" override semantics) - all confirmed byte-for-byte
    identical to CPython; see `examples/starred_dict_unpack.py`.
  - Full regression suite after this batch: 43/43 (was 39/39; +4 new
    differential test files, 0 regressions).

- **CLI expanded from two modes (`build`/legacy `-o`) to five real
  subcommands** — `pytocppiler check <file>` (lex+parse+codegen validation only,
  writes nothing — fast for editors/CI), `pytocppiler transpile <file> [-o out]`
  (the old `-o` legacy flow, now a named subcommand with an auto-named
  default output, `-o` kept working standalone for backward compatibility),
  `pytocppiler build <file>` (now compiles only — portable *and* `-march=native`
  binaries by default — and deliberately does **not** auto-run, unlike the
  old `build`), `pytocppiler run <file>` (new: compiles exactly one binary, using
  the fastest profile available since it always executes on the same
  machine it just compiled on, then runs it immediately — this is what the
  old `build` used to do, and what bare `pytocppiler <file>` drag-and-drop still
  maps to, so that behavior is unchanged end-to-end), and `pytocppiler inspect
  <file>` (new: parses the file and prints a structural summary — imports,
  classes with their methods, functions with parameter lists, top-level
  variables, other-statement count — then still confirms it would
  transpile cleanly, without writing any file). Added global flags
  `--verbose` (stage timings, resolved `-I` search paths, exact compiler
  commands), `--debug` (`-g -O0 -fsanitize=address,undefined` instead of
  optimized flags), `--release` (skip the portable build, keep only
  `-march=native`), and `--version`. `-o` is now a hard error outside
  `transpile` rather than being silently accepted/ignored by other
  subcommands. `tests/run_tests.sh` is unaffected (it already called the
  legacy `pytocppiler <file> -o <output.cpp>` form directly, which still works
  identically) — reran the full suite after this change: still 39/39.

- **`import`/`from ... import` support added** — previously entirely
  out of scope (section 11.5), now implemented for flat, single-file
  modules: `import a [as b]`, `import a, b as c`, `from a import x [as
  y], ...`, and `from a import *`. Module resolution searches, in order,
  the entry file's own directory, every `-I` directory given on the
  command line, and (only if still not found) every directory in a
  discovered `python3`/`python` interpreter's own `sys.path` - the "also
  find it from a Python installation" fallback explicitly requested, so
  a simple pure-Python stdlib/site-packages module (most real stdlib
  modules still won't compile due to generators/C-extensions/decorators/
  etc. they rely on - a clear error names the first unsupported
  construct) or a user's own helper file alongside the entry script both
  resolve the same way. Implementation approach: a pre-pass
  (`Codegen::lowerImports`, running even before `lowerClasses` since an
  imported file may itself define classes) resolves each imported file
  exactly once (cached by resolved absolute path, cycle-detected),
  merges its `def`/`class` statements directly into the single combined
  program's own top level (unmangled - verified real top-level name
  collisions across files are a hard compile error with a clear message,
  deliberately never silently resolved by guessing or auto-renaming),
  collects its remaining top-level code into a synthetic zero-arg
  function that runs exactly once at the exact point the `import`
  statement appeared (matching CPython's own "a module's top-level code
  runs once, at first import" timing), and rewrites `module.attr`/
  `module.method(...)` syntax into a direct, unqualified reference at
  compile time (a purely structural AST rewrite, validated against the
  real target module's symbol table, with a dedicated whole-file
  ambiguity check rejecting any file that also reuses a module alias
  name for an ordinary variable/parameter - the rewrite has no scope-
  awareness of its own, so this check is what keeps it safe). Net
  effect confirmed in the generated C++ output: an imported function
  compiles to a direct call to a plain top-level C++ function, with zero
  runtime indirection of any kind - genuinely as fast as if its source
  had been pasted into the main file by hand. Verified byte-for-byte
  against CPython for: `import`/`import as`/`from import`/`from import
  as`/`from import *` together in one program, a class reached through a
  module, and a module's own top-level side-effect code running exactly
  once; also verified (as compile-time errors, matching CPython's own
  `ImportError`/circular-import failure modes in spirit, though CPython
  itself handles circular imports inconsistently depending on what's
  referenced - this engine instead always rejects them outright with a
  full `a -> b -> a` chain) for: a module not found anywhere, a dotted/
  package import, a circular import, an import nested inside a function,
  an unknown `from`-imported attribute, a cross-file name collision, and
  reuse of a module alias name as an ordinary variable. `tests/
  run_tests.sh` was also fixed to export `PYTHONPATH` pointing at
  `examples/` so the real-CPython reference run can resolve a sibling
  example module the same way this engine does (discovered via the new
  `examples/imports.py` + `examples/import_helper.py` pair, now part of
  the permanent regression suite). All 39 regression tests pass (37
  pre-existing + these 2 new ones).
- **`class` (OOP) support added** — previously one of the largest
  deliberately out-of-scope language areas (section 11.5), now fully
  implemented for the common single-inheritance case: `class Name:` /
  `class Name(Base):`, `__init__`, instance attributes (`self.x = ...`,
  including augmented/chained attribute assignment), methods, bound
  methods as first-class values, `super().method(...)` resolved
  lexically (matching CPython's own `super()` semantics, not
  `type(self)`), `__str__`/`__repr__` operator hooks, and
  `isinstance`/`type()` recognizing user-defined classes (with
  CPython-matching `<class '__main__.Name'>` module-qualified `type()`
  output). Implementation approach: a one-time pre-codegen AST lowering
  pass (`Codegen::lowerClasses`) rewrites every top-level `class` into
  its methods as ordinary (mangled, dynamic-dispatch) top-level
  `FunctionDef`s plus a lightweight registration marker, so every other
  existing analysis/codegen pass (scope/free-variable analysis, type
  inference, fast-path selection, lambda hoisting) stays completely
  unaware that classes exist at all - zero risk of silently
  mis-analyzing a class the way a half-integrated special case could.
  Runtime representation: a class instance is a `pyrt::Val` tagged
  `K::Object` (class name + a per-instance attribute dict); methods live
  in one process-wide registry (`pyrt::classRegistry()`) keyed by class
  name, shared across every instance, walked via a simple
  single-inheritance base-chain lookup for both ordinary dispatch and
  `super()`. See section 8.11 for the full feature writeup, worked
  examples, and the complete, honest list of disclosed narrowings (no
  multiple inheritance/metaclasses/classmethod/staticmethod/property/
  dataclasses/operator-overloading-beyond-str-repr, classes are
  module-top-level only, a class name is only valid as a constructor-call
  callee). Verified byte-for-byte against CPython via
  `examples/classes.py` plus targeted inheritance/`super()`-chain/bound-
  method/attribute-mutation/`isinstance`/`type()` stress tests. All 37
  existing regression tests continue to pass unmodified (36 pre-existing
  + the new `classes.py`).
- **Real correctness bug found and fixed: call-site argument binding
  silently accepted invalid shapes.** `f(1, 2, 3)` against `def f(a, b):`
  (too many positional arguments), `f(1, b=2, c=3)` (an unrecognized
  keyword with no `**kwargs` to catch it), and `f(1, 2, a=5)` (the same
  parameter bound both positionally and by keyword) all used to run
  without error, silently discarding the excess/conflicting argument
  instead of raising CPython's own `TypeError`s - discovered while adding
  positional-only/keyword-only (`/`/`*`) parameter marker enforcement
  (previously accepted at parse time but completely unenforced). Both are
  now fixed together via a complete rewrite of the argument-binding
  codegen, matching CPython's exact error precedence and message wording
  for every case: too-many-positional, positional-only-passed-as-keyword,
  multiple-values-for-argument, unexpected-keyword, and a single batched
  missing-required-arguments message (positional misses reported before
  keyword-only ones, Oxford-comma-joined for 3+ names) - see section 8.4
  and `examples/arg_binding.py`. The native `_fast` call overload (for
  ordinary, marker-free functions called with exactly the right native-
  typed positional argument count) is completely unaffected and keeps its
  original zero-overhead performance; only functions using a `/`/`*`
  marker opt out of it, always using the newly-correct dynamic path.
- ~~No `try`/`except`/`finally`/`raise`~~ — **fixed**: full `try`/`except`
  (bare, single-type, multi-type tuple, `as name:` binding)/`else`/
  `finally`/`raise`/bare `raise` (re-raise), all matching CPython's exact
  semantics - see section 8.3 for the full write-up and narrowings. Two
  real correctness bugs were found and fixed while building/testing this:
  (a) the native `/` fast-path for two already-proven-numeric operands
  emitted raw, unchecked C++ division, silently skipping the
  `ZeroDivisionError` check that only existed on the boxed/dynamic
  division path - `1 / 0` inside a `try` used to skip straight past a
  matching `except ZeroDivisionError:` instead of raising; (b)
  `type(caught_exception)` used to print the fixed literal `<class
  'exception'>` for every exception regardless of its real tag, instead of
  the actual raised type name (e.g. `<class 'ValueError'>`). Both are
  fixed and covered by `examples/exceptions.py`.
- ~~No decorators~~ — **fixed**: `@dec`/`@dec(args)`, including stacking
  (`@d1\n@d2\ndef f(): ...`), decorator factories, recursive decorated
  functions, `global`-mutating decorators, and `*args`/`**kwargs`
  forwarding, all matching CPython's exact `f = d1(d2(f))` application
  order and runtime behavior. Before this fix, `@dec\ndef f(): ...` parsed
  without error but **silently dropped the decorator entirely** (`f`
  behaved as if undecorated) - a correctness bug worse than a hard error,
  now fixed. See section 8.4's "Decorators" subsection and
  `examples/decorators.py`. As a byproduct, a `def` nested inside a
  module-level `if`/`for`/`while` block (previously only reachable as a
  main()-local variable invisible outside that block) is now correctly
  promoted to a real C++ global, like every other module-level name,
  fixing that narrowing too.
- ~~No `isinstance`/`type`/`id`~~ — **fixed**: see section 8.10.
- ~~No `%`-style string formatting / `str.format()`~~ — **fixed**: see
  section 8.6.
- ~~Starred-unpack targets~~ — **fixed**: `a, *b, c = [...]` now works in
  every position (leading `*b, c = ...`, middle `a, *b, c = ...`, trailing
  `a, *b = ...`), binds an empty list when nothing is left over (`m, *n =
  [1]` → `n == []`), works nested inside a sub-pattern (`a, (b, *c), d =
  [1, (2, 3, 4), 5]`), and works as a `for`-loop target (`for first, *rest
  in rows:`). At most one star per comma-list is enforced at parse time
  with CPython's own diagnostic. While implementing this, a **real
  pre-existing correctness bug** was found and fixed: tuple/list-unpack
  length was never checked at all, so `a, b = [1, 2, 3]` used to *silently
  succeed* (dropping the third element) instead of raising `ValueError:
  too many values to unpack (expected 2)` like CPython — this is fixed for
  every unpack site (plain/chained assignment, nested patterns, `for`-loop
  targets, comprehension targets), which also fixed a second, milder
  divergence where too-few-values unpacking raised the wrong exception
  type (`IndexError` instead of CPython's `ValueError` with its exact
  wording). See `examples/starred_unpack.py`.
- ~~`.sort()`/`sorted()` do not support `reverse=`~~ — **fixed**: both honor
  `reverse=True`/`reverse=False` exactly like CPython.
- ~~`dict`/`set` use a linear scan internally~~ — **fixed**: both are now
  backed by an open-addressing hash table (power-of-two sized, 4x growth on
  rehash; expected O(1) insert/lookup/delete), verified for correctness by
  `examples/dict_set_stress.py`, including 50,000-entry dict/set stress.
  Earlier notes included timing ratios against an older implementation and
  CPython, but those workload-specific figures have not been remeasured on
  this checkout and are intentionally omitted; the current benchmark table
  in section 4 is the only project-wide performance comparison.
- ~~No ternary conditional expressions~~ — **fixed**: `x if cond else y`
  is fully supported, including chaining (`a if c1 else b if c2 else c`)
  and correct short-circuit evaluation (only the taken branch's side
  effects run). See `examples/ternary_and_unpack.py`.
- ~~No nested tuple unpacking~~ — **fixed**: `a, (b, c) = ...` works to
  arbitrary nesting depth, both in plain assignment statements and in
  `for` loop targets (`for name, (math, sci) in data:`). The one remaining
  narrow gap: a statement whose *very first* token is `(` (e.g.
  `(a, b), c = ...` as opposed to `a, (b, c) = ...`) isn't recognized as an
  assignment yet - put the nested group after the first target instead.
- ~~No walrus operator (`:=`)~~ — **fixed**: assignment expressions work
  anywhere an expression is allowed (`if (n := compute()) > 0:`,
  `while (line := f()):`, inside call arguments, etc.), including chaining
  (`(a := (b := 5))`) and correctly declaring the target as a local of the
  enclosing function/top-level scope. See `examples/walrus.py`.
- ~~No slice-assignment~~ — **fixed**: `lst[a:b] = [...]` (splice, can
  change length), `lst[a:b:c] = [...]` (extended slice, must match length
  exactly - raises the same `ValueError` CPython does otherwise), negative
  indices, negative step, and omitted bounds (`lst[:] = ...`) all work.
  Assigning to a slice of a `tuple` correctly raises `TypeError` (tuples are
  immutable). Augmented slice assignment (`lst[a:b] += rhs`) is also
  supported with single evaluation of the target and bounds, list-style
  iterable `+=`, and the extended-slice length check; see
  `examples/aug_assign.py`.
- ~~No call-site `*`/`**` argument spreading~~ — **fixed**: `f(*args)`,
  `f(**kwargs)`, and mixed forms (`f(1, *rest, key=val, **more)`) all work
  when calling a plain user-defined function by name, including forwarding
  patterns (`def g(*args): return f(*args)`), with every argument
  expression evaluated exactly once, left to right, matching Python's
  evaluation order (no double-evaluation of a side-effecting spread
  expression). `**expr` validates that the spread value is a `dict` with
  string keys, raising the same `TypeError`s CPython does otherwise. See
  `examples/spread_args.py`. Later extended to also work when the callee is
  a dynamic/first-class value (a variable, a list/dict element, a returned
  function) — see section 8.5.
- **Also fixed, as a byproduct of this work**: module-level ("global")
  variables are now correctly readable *and* mutable-via-reference (e.g.
  `counter[0] += 1`, `some_list.append(x)`) from inside *any* function,
  top-level or nested, without needing a `global` declaration — matching
  real Python's module-scope visibility rules. Previously, a plain
  top-level function had no way to see module-level variables at all (they
  were emitted as locals inside the generated `main()`, invisible to
  separately-compiled top-level functions); they're now emitted as true
  C++ translation-unit-scope globals instead, with zero runtime overhead
  and no change to how a function's own same-named local correctly shadows
  the global.
- ~~No f-string self-documenting `=` specifier~~ — **fixed**: `f"{expr=}"`
  (Python 3.8+) prints the exact source text up to and including the `=`,
  verbatim whitespace and all, followed by the value — defaulting to
  `repr()` formatting unless an explicit `!conv`/`:format_spec` overrides
  it, exactly matching CPython (`f"{x=}"` → `x=5`, `f"{x = :.2f}"` →
  `x = 5.00`, etc.). See `examples/fstring_debug.py`.
- ~~No `global`/`nonlocal` statements~~ — **fixed**: `global name` lets a
  function rebind a module-level variable directly (not just mutate it
  through a container reference, which already worked); `nonlocal name`
  lets a nested function rebind an enclosing *function's* variable
  directly, including through multiple levels of nesting, sharing the
  real captured storage rather than creating a fresh local shadow — both
  exactly matching CPython's scoping rules. Proven `float`/`bool` values can
  retain native storage across a closure boundary; Python `int` values stay
  boxed so they can promote to BigInt. See `examples/global_nonlocal.py`.
- ~~No bitwise operators~~ — **fixed**: `& | ^ ~ << >>` and their augmented
  forms (`&= |= ^= <<= >>=`) are all supported with exact CPython semantics,
  including the `bool`-preserving quirk (`True & False` is `False`, not
  `0`, but widens to `int` the moment either operand is a plain `int`;
  shifts always return `int`), the `TypeError` CPython raises for a `float`
  operand, and the `ValueError: negative shift count` for a negative shift
  amount. Python `int` operands stay in `pyrt::Val` and promote to BigInt as
  needed; boolean-only bitwise operations can still use native `bool` code.
  Hex (`0xFF`),
  octal (`0o17`), and binary (`0b1010`) integer literals (with `_` digit
  separators, e.g. `0xff_ff`) were added alongside this, since they're the
  idiomatic way bitmasks are written. Integers are real arbitrary-precision
  bignums (section 2/11.1) — a shift or mask producing a value past 64 bits
  (e.g. `1 << 100`) promotes transparently rather than overflowing. See
  `examples/bitwise_ops.py`.
- ~~No list/dict/set comprehensions~~ — **fixed**: `[x*2 for x in xs]`,
  `{k: v for k, v in pairs}`, `{x for x in xs if cond}`, and generator
  expressions (`sum(x for x in xs)`) are all supported, including multiple
  `for` clauses (`[x*y for x in a for y in b]`), multiple chained `if`
  filters, nested-unpack `for` targets (`for k, v in d.items()`), and
  arbitrary nesting (`[[y for y in range(x)] for x in range(4)]`). A `for`
  clause iterating `range(...)` uses a specialized BigInt-counter loop, just
  like a plain range-based `for` statement; it avoids general-iterator
  dispatch without imposing an int64 limit. See
  `examples/comprehensions.py`.
- ~~Missing builtins: `any`, `all`, `enumerate`, `zip`, `reversed`,
  `round`, `divmod`, `pow`, `chr`, `ord`, `repr`, `bin`, `hex`, `oct`,
  `hash`~~ — **fixed**: all 15 are now supported, matching CPython's exact
  return values and error messages — including the subtle cases: `round()`
  correctly reproduces CPython's famous float-rounding behavior (e.g.
  `round(2.675, 2) == 2.67`, not the naive `2.68` a scale-and-round-to-int
  approach would give, by formatting against the exact binary value rather
  than an intermediate floating-point multiplication that can itself
  introduce representation error); `pow()` supports both modular
  exponentiation (`pow(2, 10, 1000)`) and, since Python 3.8, the
  negative-exponent modular-inverse form (`pow(2, -1, 5)`), raising the
  same `ValueError: base is not invertible for the given modulus` CPython
  does when no inverse exists; `chr`/`ord` handle the full Unicode code
  point range via UTF-8 encoding/decoding, not just ASCII. `enumerate`,
  `zip`, `reversed`, `map`, `filter`, and generator expressions return lazy
  iterators rather than lists; their consumers are documented in sections
  8.8 and 8.10-8.11. See
  `examples/builtins_batch.py` and `examples/live_iterator_semantics.py`.
  `iter()`/`next()` are also supported, along with `lambda`/first-class
  functions and the type-introspection builtins described earlier in this
  section.
- ~~No `lambda` / first-class functions~~ — **fixed**: `lambda params:
  expr` (multiple params, defaults, `*args`/`**kwargs`, closures,
  recursion through a captured variable, nested lambdas) and general
  first-class function values (`f = some_def`, storing in a list/dict,
  returning one, calling through any of those dynamically) are both
  supported. `key=` on `sorted()`/`.sort()`/`min()`/`max()` works with a
  lambda or a plain builtin name (`key=len`, `key=abs`, etc.) as the key
  function, calling it exactly once per element. `map()`/`filter()`
  (including `filter(None, ...)`) are also implemented as lazy iterators;
  see `examples/lambda.py`, `examples/map_filter.py`, and section 8.5.
- ~~No triple-quoted strings~~ — **fixed**: `'''...'''` and `"""..."""`
  (including the `f"""..."""` form) now work, spanning multiple source
  lines, with embedded single/double quotes and backslash escapes handled
  exactly like CPython. A bare string-literal statement (the common
  docstring position, at the top of a module/function body) now parses as
  a harmless discarded expression statement too — matching CPython's
  runtime no-op behavior, though `__doc__` attribute introspection isn't
  supported yet (that needs attribute access on function/module objects,
  which is a separate, larger feature). See
  `examples/triple_quoted_strings.py`.
- ~~No `assert`/`del`, no chained assignment, no `for`/`while...else`, no
  raw strings~~ — **fixed**, all four:
  - `assert cond` / `assert cond, message` raises `AssertionError` exactly
    like CPython (message is `str()`'d, same as CPython).
  - `del container[key]` / `del container[a:b]` (item/slice deletion,
    including the exact `IndexError`/`KeyError` messages CPython raises).
    ~~Deleting a plain variable name (`del x`) is a disclosed narrowing -
    not supported~~ — **FIXED** for tracked function locals and module
    globals, including a name routed through `global x`, by reusing the
    binding-state flags (see section 9 item 4 and this section's `del`
    entry above). Parameters, `nonlocal` names, function-local nested-`def`
    names, and direct top-level free-function names still receive a clear
    compile error for plain-name deletion rather than a silent difference.
  - `for`/`while` loops now support the `else` clause (runs only if the
    loop completed without `break`), with zero overhead for the loops
    that don't use it.
  - Chained assignment (`a = b = c = value`) for any mix of
    simple/subscript/slice targets.
  - Raw strings (`r"..."`, `rf"..."`/`fr"..."`) - backslashes kept
    literal. (At the time of this historical entry, byte strings
    (`b"..."`) were explicitly not yet supported and raised a clear
    compile error rather than silently behaving like a plain `str`; this
    has since been **FIXED** — see section 8.15 and the entry below.)

  Also fixed as part of this work: a **pre-existing compile bug** in
  nested subscript assignment (`grid[0][0] = 9` failed to even compile)
  was found and fixed - `setItem`/`delItem`/`setSliceVal`/`delSliceVal`
  took their container by non-const reference for no real reason (they
  only ever mutate the shared list/dict the `Val` points to, never the
  `Val` wrapper itself), which rejected any container expression that
  wasn't a plain variable (like the inner `grid[0]` of a chained
  subscript). Changed to `Val const&`, a strictly more permissive,
  zero-cost signature. See `examples/assert_del_chained_rawstr.py`.
- ~~`for i in range(...)`: the loop variable held the wrong value after
  the loop ended~~ — **fixed**: a plain `for i in range(5): pass` followed
  by `print(i)` printed `5` instead of CPython's `4`: the "range fast
  path" codegen used the Python loop variable itself as the raw C++
  `for`-loop counter, which — exactly like a bare `for (int i=0;i<5;i++)`
  in C++ — leaves the variable holding the one-past exit-condition value
  after the loop ends normally, whereas real Python leaves it bound to the
  *last successfully iterated* value. This affected **every** `for ... in
  range(...)` loop whose variable was read after the loop body (a fully
  legal, common Python idiom), and silently broke the `lambda i=i: ...`/
  `def f(i=i): ...` loop-variable-freezing idiom for the exact same
  reason. The original fix introduced a separate loop counter and assigned
  each successful value into the Python variable at the top of the body.
  That counter was later widened to BigInt with the arbitrary-precision
  integer implementation below, preserving both post-loop binding and
  unbounded `range()` semantics. See `examples/loops.py` and section 11.1.
- ~~A `def`/`lambda` parameter default that reads an outer variable of the
  same name (e.g. `def f(i=i):`, `lambda i=i: ...`) always evaluated to
  `None`~~ — **fixed**, in two stages (see section 11.1 for the complete
  root-cause writeup): first, a crash where the default read the
  parameter's own not-yet-assigned slot instead of the outer variable;
  then, a deeper semantic fix making every closure's defaults evaluate
  exactly once, at creation time, instead of per-call — which is what
  makes `lambda i=i: ...` work correctly for freezing a loop variable,
  including at true module top level. See `examples/loop_capture.py`.
- ~~A `def` nested inside an `if`/`for`/`while` block (not directly in a
  function or at the true top level) crashed the C++ compiler the moment
  it was called~~ — **fixed**: such a `def` was always correctly emitted
  as a closure variable, but call sites and bare-name value references
  still incorrectly tried to call/reference a free-function name that was
  never generated for it. See `examples/nested_def_in_block.py`, and
  section 11.1 for full detail.

- **Generators are now TRUE lazy coroutines, not eager whole-body
  materialization** (AUTONOMOUS FULL-IMPLEMENTATION MODE directive, item
  5): every generator `def` (top-level, nested/closure, or a method) used
  to run its *entire* body immediately on call, collecting every yielded
  value into a `std::vector<pyrt::Val>` before returning anything - so a
  genuinely infinite generator (`while True: yield x`, relying purely on
  an external consumer `break`ing out) would hang/OOM instead of working,
  and side effects (e.g. a `print` inside the generator) all happened up
  front rather than interleaved with consumption. Replaced with a real
  C++20 coroutine (`co_yield`/`co_return`) backing: a generator function
  now compiles to an ordinary `pyrt::Val`-returning entry point (so it
  stays a perfectly normal first-class callable, usable anywhere any
  other function value is) whose body just binds parameters, builds one
  `[=]`-capturing coroutine-lambda (`pyrt::GenTask`, see its extensive
  doc comment in `runtime/pyrt.hpp`), and returns `pyrt::makeGenIterator`
  of it - which produces a plain `K::Iterator` value, so every *existing*
  `K::Iterator` consumer (the `for`-loop's already-lazy pull-based
  branch, `next()`, `list()`/`tuple()`/`sorted()`, `yield from`
  delegation, etc.) gets genuine laziness with ZERO additional code,
  since nothing ever tries to drain it into a vector up front unless the
  consumer itself asks for that (`list(gen())` legitimately drains it,
  exactly like real Python; `for x in gen(): ... break` does not).
  `yield from other_iterable` dispatches on the source's runtime kind:
  if it's itself already a `K::Iterator` (e.g. chaining to another
  generator, or `itertools.count()`), it pulls and re-yields one value
  at a time so an entire multi-generator `yield from` CHAIN stays fully
  lazy end to end; any other (inherently finite) iterable kind is simply
  drained via the existing `iterableToList`. A genuinely tricky
  correctness bug was found and fixed during implementation: a capturing
  lambda whose own `operator()` IS the coroutine only has its *hidden
  `this` pointer* (not a deep copy of captured members) copied into the
  coroutine's heap frame per the C++20 standard, so if the closure object
  were a short-lived C++ stack temporary (as it naturally would be from
  the obvious "just call the lambda and wrap the result" approach), every
  resume after the wrapper function returned would dereference a
  dangling pointer - silent memory corruption (manifesting as nonsense
  values, not a clean crash every time) rather than an immediate, easy-
  to-spot bug. Fixed by heap-allocating the closure object itself (not
  just the coroutine handle) via `std::make_shared` inside
  `pyrt::makeGenIterator` and keeping that `shared_ptr` alive for exactly
  as long as the returned iterator value is - see that function's own
  extensive doc comment in `runtime/pyrt.hpp` for the full writeup.
  Verified byte-for-byte against CPython: a truly infinite generator
  consumed via a bounded `for`/`break`, an infinite Fibonacci generator,
  a `yield from` chain delegating all the way to an infinite generator
  (still fully lazy and terminating immediately on `break`), a generator
  nested inside another function (closure, capturing the enclosing
  function's own parameter), a generator method on a class (capturing
  `self`), early `return` inside a generator, and an exception raised
  mid-generator-body propagating out of the exact `next()` call that
  resumed it (catchable by an ordinary `try`/`except` around the
  consuming loop) - all now included in `examples/generators.py`'s
  updated/expanded coverage. The current generator protocol and placement
  narrowings are documented in section 8.17: `.send(value)` now resumes
  ordinary `yield` expressions, while `.throw()`/`.close()` and
  `GeneratorExit`-based close cleanup remain unsupported. That earlier
  implementation-stage full-suite result was 58/58; it predates the current
  regressions and is not the post-feature result. Current validation is
  recorded in section 8.17.

- **`math` module added (near-universal real-world dependency that was
  previously 100% unsupported - `import math` unconditionally failed
  with "no module named 'math'")**: new pure-Python shim (see
  `builtinShimModuleSource`'s `"math"` entry in `src/compiler/codegen.cpp`)
  exposing `pi`/`e`/`tau`/`inf`/`nan` plus `sqrt`/`fabs`/`exp`/`expm1`/
  `log1p`/`log`/`log2`/`log10`/`sin`/`cos`/`tan`/`asin`/`acos`/`atan`/
  `atan2`/`sinh`/`cosh`/`tanh`/`asinh`/`acosh`/`atanh`/`degrees`/
  `radians`/`pow`/`copysign`/`fmod`/`remainder`/`isnan`/`isinf`/
  `isfinite`/`floor`/`ceil`/`trunc`/`factorial`/`gcd`/`lcm`/`comb`/
  `perm`/`dist`/`hypot`/`isclose`/`prod`/`ulp`, each a one-line Python
  wrapper calling straight into a new native `pyrt::math*` function in
  `runtime/pyrt.hpp` via the same `__nativeName(...)` hook mechanism the
  `sys` shim's `__write_stdout` already used. The native functions
  delegate directly to C++'s `<cmath>` (the same underlying libm
  CPython's own C extension itself links against), so transcendental/
  trig results match bit-for-bit; `floor`/`ceil`/`trunc` return a real
  (possibly arbitrary-precision) Python `int` exactly like CPython
  (including an exact-bignum path for a float magnitude beyond int64,
  via `frexp`/bit-shifting into a `BigInt`, not a lossy cast);
  `factorial`/`comb`/`perm` reuse the engine's existing bignum
  multiplication (`pyrt::mulIntOrBig`) so e.g. `math.factorial(25)`
  produces the exact 26-digit integer, not an overflowed/approximate
  one. Domain errors (`sqrt(-1)`, `log(0)`, `asin(2)`, etc.) raise the
  exact same `ValueError: math domain error` text CPython uses. Verified
  byte-for-byte against CPython across all of the above (including the
  big-factorial and float-to-bignum-floor cases) in the new permanent
  regression test `examples/math_module.py`. Full suite re-run clean, no
  regressions, 58/58.

- **`itertools` module added**, plus three real bugs found and fixed
  while building it (all now permanently regression-tested):
  - New pure-Python shim (`builtinShimModuleSource`'s `"itertools"`
    entry) covering `count`, `cycle`, `repeat`, `chain` (including
    `chain.from_iterable`), `islice`, `compress`, `starmap`,
    `accumulate`, `takewhile`, `dropwhile`, `filterfalse`,
    `zip_longest`, `product`, `permutations`, `combinations`,
    `combinations_with_replacement`, `groupby`, `pairwise`, `batched`.
    Each is an ordinary `yield`-based generator function/class, which -
    thanks to the true-lazy-coroutine change above - means
    `itertools.count()`/`cycle()`/`repeat()` are REAL infinite lazy
    iterators here too, not an approximation (`list(itertools.islice(
    itertools.count(), 5))` genuinely terminates rather than hanging).
    Verified byte-for-byte against CPython for all of the above in the
    new permanent regression test `examples/itertools_module.py`.
  - **Found and fixed: a user-defined class whose `__iter__` is itself
    written as a `yield`-based generator method (an extremely common
    idiom - needed by the `itertools.chain` class above, and by plenty
    of real-world code) stopped working the moment generators became
    true `K::Iterator` coroutines**, because every `__iter__`/`__next__`
    consumption path (`iterableToList`, the `for`-loop's `K::Object`
    branch, and the list/set/dict-comprehension `K::Object` branch) had
    been written assuming `__iter__` always returns another `K::Object`
    (so it could call a hand-written `__next__` on it) - raising
    `TypeError: iter() returned non-iterator of type 'itertools_iterator'`
    the instant `__iter__` returned a true generator instead. Fixed by:
    (1) `iterableToList`'s `K::Object` branch now checks for a
    `K::Iterator` result from `__iter__` and pulls directly from it; (2)
    the `for`-loop's and comprehensions' `K::Object` branches were
    rewritten to go through `pyrt::iterBuiltin` (which already calls
    `__iter__` exactly once without assuming the result's kind) followed
    by a genuinely lazy `pyrt::nextBuiltin`-based pull loop - which
    transparently handles BOTH a hand-written `__next__` method and a
    `__iter__` generator uniformly, and, as a direct benefit, makes a
    `for`/comprehension over a custom class with an INFINITE generator
    `__iter__` now also correctly lazy (terminates immediately on
    `break`) instead of the old design's eager full-drain. Also added
    the same `K::Iterator` dual-path handling to list/set/dict
    comprehensions directly (`[x for x in some_generator()]`), which had
    no `K::Iterator` branch at all before this fix (generators used to
    return a `K::Object`, which happened to fall into the comprehension's
    existing `K::Object` branch - true generators do not). Verified
    byte-for-byte against CPython (including the infinite-class-generator-
    with-early-`break` case) in the new permanent regression test
    `examples/class_generator_iter.py`.
  - **Found and fixed: calling a `@staticmethod` or plain method THROUGH
    THE CLASS ITSELF (`ClassName.method(...)`, needed by `itertools.
    chain.from_iterable(...)`) was entirely unsupported** - `methodCall`
    had no handling at all for a `K::Type` receiver (only `getAttr` did,
    and only for non-callable class-level attributes), so it fell through
    to a generic `AttributeError: 'type' object has no attribute '...'`
    for every such call. Fixed by adding a dedicated `K::Type` branch to
    `pyrt::methodCall`: a `@staticmethod` is called exactly as written; a
    `@classmethod` gets the class name string prepended (this engine's
    existing disclosed `cls`-is-a-string narrowing); an ordinary method
    accessed this way is real Python's "unbound method call" form
    (`ClassName.method(an_instance, *rest)`, the instance simply being
    the method's already-explicit first argument). `getAttr`'s matching
    branch (a *reference* to `ClassName.method`, not an immediate call -
    e.g. `f = itertools.chain.from_iterable`) now returns a proper bound
    callable `ValFunc` wrapping `methodCall`, so storing/passing it
    around like any other first-class function value works too. Verified
    byte-for-byte against CPython in the new permanent regression test
    `examples/static_classmethod_via_class.py`.
  - **Found and fixed: `itertools.accumulate(iterable, initial=...)`
    didn't yield the `initial` value itself as the first element** (real
    CPython's documented behavior: "the accumulation leads off with
    `initial`... the output has one more element than the input
    iterable"). Fixed in the shim's own Python source. Covered by the
    same `examples/itertools_module.py` regression test.
  - Full suite re-run clean, no regressions.

- **`collections` module shim added (`deque`, `defaultdict`, `Counter`,
  `OrderedDict`, `namedtuple`), plus three real, previously-latent
  correctness bugs found and fixed along the way:**
  - New pure-Python shim (`builtinShimModuleSource`'s `"collections"`
    branch, same technique as `itertools`/`functools`/`contextlib`):
    `deque` (full wrapper class over `self._items`, including `maxlen`
    truncation on `append`/`appendleft`/`__init__`, `rotate`,
    `extendleft`, `__reversed__`, and the rest of the real `deque` method
    surface), `defaultdict` (`default_factory`-driven `__getitem__`,
    full dict-like method surface), `Counter` (`most_common`, `elements`,
    `total`, `update` from both a mapping/iterable and kwargs, `__add__`/
    `__sub__` with CPython's positive-only-result filtering), and
    `OrderedDict` (`move_to_end`, `popitem`, ordered `__eq__`/`__repr__`
    matching CPython's own `OrderedDict([(k, v), ...])` form) are all
    wrapper classes (this engine's `K::Dict`/`K::List` are native
    value-kind representations, not `K::Object` instances with a method
    table, so there is no way to literally *subclass* them - every
    wrapper instead holds a private native container in a `self._data`/
    `self._items` attribute and re-implements the relevant dunder
    protocol directly against it, derisked beforehand via a standalone
    diff-tested custom-class dunder-protocol check).
  - **`collections.namedtuple(typename, field_names, ...)` gets REAL,
    non-wrapper support** - recognized structurally at the exact shape
    `NAME = namedtuple('NAME', [...])` (new `Codegen::
    expandNamedtupleAssign`, hooked into the same top-level-statement
    lowering pass as `class` statements, right alongside
    `expandDataclass`/`expandTotalOrdering`), because real CPython's
    `namedtuple` dynamically builds an entirely new runtime type from its
    arguments - something with no equivalent in this engine's
    compile-time-only class model. A real native class is synthesized in
    its place instead, giving every "named tuple" true, fully fast-path-
    eligible class-instance semantics: fields, `__init__` (with trailing
    `defaults=` support), `__repr__` (`TypeName(f=1, ...)`), `__eq__`
    (compares equal to any tuple of equal values, matching namedtuple's
    real `tuple` inheritance), `__iter__`/`__len__`/`__getitem__`
    (integer-indexes/iterates fields in order), `_asdict()`, `_replace(
    **kwargs)`, `_make(iterable)`, and a `_fields` class attribute. Both
    the space/comma-separated-string form (`namedtuple('P', 'x y z')`)
    and the list/tuple-of-strings form are accepted, matching CPython's
    own two accepted forms. Disclosed narrowings: `rename=True` is not
    supported (every field name must already be valid/unique), and
    `field_names`/`defaults` must be compile-time-literal expressions
    (same category of narrowing as `@dataclass`'s always-literal
    fields). `_make` constructs the literal named type directly rather
    than truly dynamically dispatching through its `cls` classmethod
    parameter (this engine has no runtime-subclassing model for these
    synthesized classes to begin with). Covered end-to-end, byte-for-
    byte verified against CPython, by the new permanent regression test
    `examples/collections_module.py`.
  - **Found and fixed: `dict(x)` and `dict(**kwargs)`-style construction
    silently ignored every argument and always produced an empty dict**
    (`emitBuiltinCall`'s `"dict"` case unconditionally returned
    `pyrt::Val::dict_({})` regardless of what was passed) - a real
    silent-miscompile correctness bug, not merely a missing feature.
    Fixed by routing through a new `pyrt::dictInitFrom` runtime helper
    (accepts either an existing mapping or any iterable of 2-element
    key/value pairs, exactly like real CPython's single positional
    `dict(...)` argument) plus direct keyword-argument entries applied
    afterward in left-to-right "later wins" order, matching
    `dict(mapping_or_pairs, **kwargs)` exactly. The same fix was applied
    to `dict` used as a bare callable *value* (e.g.
    `collections.defaultdict(dict)`).
  - **Found and fixed: calling the `int`/`float`/`str`/`bool` builtin
    TYPE objects with zero arguments (`pyrt::callVal`'s `K::Type`
    branch) always raised `TypeError: int() takes exactly one argument`**
    - real CPython defines zero-argument defaults for all four
      (`int() == 0`, `float() == 0.0`, `str() == ""`, `bool() == False`).
      This specifically blocked `collections.defaultdict(int)`/`
      defaultdict(list)`-style usage, whose `default_factory()` is always
      invoked with no arguments at all. Fixed by special-casing the
      zero-argument, zero-keyword form before the existing arity check.
  - **Found and fixed: `sorted(..., reverse=True)`, `list.sort(reverse=
    True)`, and the `key=`-decorated variants of both were NOT stable for
    tied keys** - implemented as an ascending `std::stable_sort` followed
    by reversing the *entire* result array, which incorrectly flips the
    relative order of every run of tied elements too (real CPython's
    `reverse=True` only flips the overall ordering direction; ties must
    keep their original relative order either way - verified against
    CPython's own documented sort stability guarantee). Fixed in all four
    call sites (`sortedVal`, `decorateSortByKey`, and `list.sort`'s two
    branches in `runtime/pyrt.hpp`) by driving `std::stable_sort`'s own
    comparator directly in the reversed direction instead of reversing
    the array afterward. Found while byte-for-byte diff-testing
    `Counter.most_common()` (which calls `sorted(..., reverse=True)`
    internally) against CPython - `examples/collections_module.py` now
    permanently covers this exact scenario (`Counter("abracadabra").
    most_common(2)`, which has a genuine tie between two counts).
  - Full suite re-run clean (69/69 passing, up from 68 - the new
    `examples/collections_module.py` regression test), no regressions.

- **`re` module shim added** (pure-Python, `builtinShimModuleSource`'s new
  `"re"` entry) — **Tier: FULLY IMPLEMENTED AND TESTED, WITH DOCUMENTED
  NARROWINGS**:
  - A hand-written, dependency-free regex engine (recursive-descent
    pattern compiler + backtracking matcher) implementing: `re.compile`,
    `re.match`, `re.search`, `re.fullmatch`, `re.findall`, `re.finditer`,
    `re.sub`, `re.subn`, `re.split`, `re.escape`, `re.error`/
    `re.PatternError`; the returned `Match` object's `.group()`/
    `.groups()`/`.groupdict()`/`.start()`/`.end()`/`.span()`; named groups
    (`(?P<name>...)`); flags `re.IGNORECASE`/`re.I`, `re.MULTILINE`/
    `re.M`, `re.DOTALL`/`re.S`, and inline whole-pattern flag prefixes
    like `(?i)`; backreferences `\1`-`\9` inside both patterns and
    substitution templates, plus `\g<name>`/`\g<N>` substitution syntax;
    lookahead `(?=...)`/`(?!...)`.
  - **Disclosed narrowings** (by design, not bugs): no lookbehind
    (`(?<=...)`/`(?<!...)`), no `re.VERBOSE`/`re.X`, inline flags are only
    honored as a whole-pattern prefix (not mid-pattern scoped groups),
    `(?P=name)` backreferences are not retranslated, no `endpos`
    parameter on `match`/`search`/etc.
  - Found and fixed one real bug while byte-for-byte diff-testing against
    CPython: `.groupdict()` returned its keys in first-seen-during-match
    order rather than the pattern's own named-group declaration order;
    fixed by tracking declaration order separately from match order.
  - Verified via `examples/re_module.py`, diffed byte-for-byte against
    CPython. Full suite re-run clean (70/70 passing).

- **`json` module shim added** (pure-Python, `builtinShimModuleSource`'s
  new `"json"` entry) — **Tier: FULLY IMPLEMENTED AND TESTED, WITH
  DOCUMENTED NARROWINGS**:
  - `json.JSONDecodeError`, `json.dumps`/`json.dump` (`indent`,
    `sort_keys` honored; `ensure_ascii` accepted but a no-op — output is
    always raw UTF-8, never `\uXXXX`-escaped, since this engine's strings
    are already real UTF-8 throughout), `json.loads`/`json.load` (a
    genuine recursive-descent JSON parser: `parse_value`/`parse_string`/
    `parse_number`/`parse_array`/`parse_object`, driven by a mutable
    `pos=[0]` cursor cell).
  - **Disclosed narrowings**: no `object_hook`/`object_pairs_hook`/`cls`/
    `default`/`parse_float`/`parse_int` customization hooks;
    `JSONDecodeError`'s message text isn't guaranteed byte-identical to
    CPython's (only the decoded *values*, and the fact that invalid input
    raises `JSONDecodeError` at all, are guaranteed).
  - Verified via `examples/json_module.py` (round-trip dumps/loads
    including nested objects/arrays, `indent=`/`sort_keys=` together,
    non-string dict keys stringified same as CPython, error-path
    `JSONDecodeError` catching), diffed byte-for-byte against CPython.

- **Found and fixed a genuine engine-correctness bug: self- and
  mutually-recursive nested (`def`-inside-`def`) closures crashed at
  runtime with `std::bad_function_call`**, discovered while implementing
  the `json` shim (`json.loads`'s own recursive-descent parser is built
  entirely out of mutually-recursive nested `def`s - exactly the shape
  that triggered it) — this was a real, previously-undetected gap in
  *every* self-recursive or forward-referencing nested function, not
  specific to `json` — **Tier: FULLY IMPLEMENTED AND TESTED** (general
  engine fix, not a stdlib-shim narrowing):
  - **Root cause #1 (stale self-capture)**: a nested `def` used to compile
    to `std::function<...> v_name; v_name = [=](...){...};` - the
    blanket-by-value `[=]` capture grabbed a copy of `v_name` *before* the
    assignment completed, so any self-recursive call from inside the
    lambda body saw a permanently-empty, pre-assignment `std::function`
    and crashed with `std::bad_function_call` the moment it was actually
    invoked (recursion only - a plain escaping/non-recursive closure was
    unaffected, since it never calls its own not-yet-fully-assigned
    name). **Fixed** by introducing `pyrt::Closure` (`runtime/pyrt.hpp`):
    a tiny `struct { std::shared_ptr<ValFunc> fn; ... }` whose heap cell
    is allocated via `Closure::make()` *before* the lambda body is built;
    the lambda then captures a copy of the `Closure` (i.e. a copy of the
    `shared_ptr`, a cheap refcount bump) by value, so a self-recursive
    call correctly sees the real implementation once `*fn` is assigned,
    while an escaped closure also stays valid forever after its defining
    function returns (no dangling reference, unlike a `[&]` capture would
    risk). `emitNestedFunctionDef` in `src/compiler/codegen.cpp` now declares every
    nested function's backing variable as `pyrt::Closure` instead of a
    raw `std::function`, at all three of its declaration/assignment
    sites (the undecorated closure, the decorator-wrapped result, and the
    module-level global pre-declaration in `run()`).
  - **Root cause #2 (sibling nested-def forward-reference/visibility)**:
    even after fixing root cause #1, several sibling `def`s nested
    directly in the same straight-line function body (e.g. `json.loads`'s
    `parse_value`, `parse_string`, `parse_number`, `parse_array`,
    `parse_object`, where an earlier-written sibling calls a
    later-written one) failed to even *compile*, with `'v_parse_string'
    was not declared in this scope'`-style errors - ordinary sequential
    C++ declaration order doesn't allow a forward reference to a name
    declared later in the same block. **Fixed** by pre-declaring (hoisting
    to the top of the enclosing body, as an already-allocated-but-not-yet-
    implemented `pyrt::Closure`) every sibling nested `def` that is a
    *direct* statement of its enclosing body (a new `ScopeNode::directStmt`
    flag - true when the `def` is NOT nested inside any `if`/`for`/`while`
    relative to that body, regardless of decorators/method-ness, as
    opposed to the pre-existing `topLevelStmt` flag which also folds in
    "undecorated and not a method" for an unrelated question). A `def`
    written inside a loop is deliberately **excluded** from this hoisting
    and keeps getting a genuinely fresh `Closure` declared at its own
    lexical position every time control re-enters it - required so that,
    e.g., `for i in range(3): def f(x, i=i): return x+i; fns.append(f)`
    still produces three independent closures, not three aliases of one
    reused cell.
  - **Root cause #3 (ambiguous implicit conversion silently picking the
    wrong one)**: after fixing #1 and #2, a *different*, subtler bug
    surfaced: a `def` nested directly inside a **module-level** `for`/
    `while` loop (e.g. `for i in range(3): def f(i=i): ...; fns.append(f)`
    at true top level) produced three closures that **all** returned the
    *last* iteration's result instead of each keeping its own `i`. Root
    cause: `pyrt::Closure` has its own `operator()` (needed so codegen can
    call a nested function directly through its C++ variable), which
    makes `Closure` itself satisfy `std::function`'s generic
    "wrap-any-callable" converting constructor - a *second*, competing
    implicit conversion path to `ValFunc`, alongside `Closure`'s own
    intended `operator ValFunc()`. The compiler silently picked the
    generic-callable-wrapping route with no diagnostic, which wraps a
    *copy of the `Closure` struct itself* - still sharing the exact same
    mutable `shared_ptr` cell - rather than a true snapshot of its then-
    current target function, so every closure appended to a list earlier
    in the loop kept "seeing through" to whatever the *final* iteration's
    reassignment left behind. **Fixed** two ways: (a) `Closure::operator
    ValFunc()` itself now does an eager snapshot (`return *fn;`, copying
    the currently-held `std::function` out by value) rather than
    returning a lambda that forwards through the live cell at call time;
    (b) added exact-match `Val::func_(Closure const&)`/
    `Val::funcNamed_(Closure const&, ...)` overloads in `pyrt.hpp` so the
    two call sites in `codegen.cpp` that convert a `Closure` into a
    `Val` (`emitNestedFunctionDef`'s raw-closure and decorator-application
    paths) always resolve to an *exact*, unambiguous match instead of
    ever risking the wrong implicit-conversion route again.
  - Verified via `/tmp/t_rec.py` (self-recursive `fact`, previously
    crashed, now correctly prints `120`), a new mutual-recursion repro
    (`is_even`/`is_odd` nested inside a function, previously would have
    hit root cause #1, now correct), and `/tmp/t_escape.py` /
    `examples/nested_closures.py` (nonlocal counter closures, and a list
    of per-loop-iteration closures each capturing the loop variable via a
    default argument - exercising both the function-nested-in-a-loop case
    and, via a new `examples/nested_def_in_block.py` regression test, the
    **module**-level-loop case that exposed root cause #3) - all byte-for-
    byte identical to CPython. `examples/decorators.py` (which has several
    decorated module-level `def`s, including ones nested inside
    `if`/`else` blocks) re-verified clean after this fix too, since an
    earlier, overly-broad attempt at the root-cause-#2 fix had briefly
    regressed it (a decorated/`if`-nested module-level `def`'s
    pre-declaration timing is governed by the *pre-existing*
    `topLevelStmt`-based module-globals mechanism, not by the *new*
    `directStmt` flag, which only applies to defs nested inside a
    function/generator body - the fix keeps these two questions properly
    separate).
  - New permanent regression coverage: `examples/nested_closures.py`
    (self-recursion, forward-referencing/mutually-recursive straight-line
    siblings, escaping `nonlocal` counters, per-iteration loop closures,
    and a dispatcher-calls-later-defined-helpers shape matching
    `json.loads`'s own structure) and `examples/nested_def_in_block.py`
    (module-level `if`/`for`/`while`-nested defs, including the loop
    case). Full suite re-run clean (**72/72 passing**, up from 70 - the
    two new regression tests), no regressions.

- **`pathlib.Path` shim, class-instantiation argument-unpacking
  (`ClassName(*args, **kwargs)`), `str.rfind`/`str.index`/`str.rindex`,
  class-based `typing.NamedTuple`/`typing.TypedDict`, a full `typing`
  module shim, `@typing.overload` support, `dict(**kwargs)` argument-
  unpacking, and multi-element subscript syntax (`obj[a, b]`)** - closing
  out the last items of category 6 (stdlib shims) from the AUTONOMOUS
  FULL-IMPLEMENTATION MODE directive:
  - **`pathlib.Path`** (`PurePath`/`PosixPath`/`PurePosixPath`/
    `WindowsPath`/`PureWindowsPath` all aliased to the same POSIX-only
    class - no real Windows-path-semantics distinction, since every
    target this engine compiles for is POSIX): a pure-Python class (in
    `builtinShimModuleSource`'s "pathlib" entry) implementing path
    joining/parsing (`name`/`stem`/`suffix`/`suffixes`/`parent`/
    `parents`/`parts`/`anchor`/`root`, `/`-joining via `__truediv__`),
    `with_name`/`with_stem`/`with_suffix`, `is_relative_to`/
    `relative_to`/`match` (simplified glob: `*`/`?` only, no `[abc]`
    character classes), equality/hash/ordering, and real OS-backed
    filesystem operations (`mkdir`/`rmdir`/`unlink`/`rename`/
    `write_text`/`read_text`/`write_bytes`/`read_bytes`/`stat`/`exists`/
    `is_file`/`is_dir`/`is_symlink`/`iterdir`/`glob`/`cwd`/`home`/
    `absolute`/`resolve`) via a small new set of genuinely native,
    OS-backed primitives in `runtime/pyrt.hpp` (`pyrt::fsExists`,
    `fsIsFile`, `fsIsDir`, `fsIsSymlink`, `fsIsAbsolute`, `fsAbsolute`,
    `fsCanonical`, `fsCwd`, `fsHome`, `fsReadBytes`, `fsWriteBytes`,
    `fsWriteText`, `fsMkdir`, `fsRmdir`, `fsUnlink`, `fsRename`,
    `fsListdir`, `fsFileSize`, `fsMtime`), bridged into the shim via new
    reserved `__fs_*` internal call names dispatched directly in
    `emitCall`. `Path.__eq__` returns a plain `False` for a non-`Path`
    comparand instead of real CPython's `NotImplemented` (this engine has
    no general `NotImplemented`-singleton builtin - see section 11's
    punch-list - so this one call site is narrowed directly instead;
    observationally identical for every realistic use, since Python's own
    `==` protocol falls back to `False` once both sides' `__eq__` decline
    anyway). `read_text()`/`write_text()` are always UTF-8 (`encoding=`/
    `errors=` accepted, ignored). No `Path.open()` (this engine has no
    generic file-object/`open()` builtin at all yet). Verified byte-for-
    byte against CPython on `examples/pathlib_module.py` (idempotent
    across repeated runs - the test cleans up its own filesystem
    artifacts at both start and end).
  - **Class-instantiation argument-unpacking** (`SomeClass(*args)` /
    `SomeClass(**kwargs)` / `SomeClass(*args, **kwargs)`): previously a
    hard compile error ("argument-unpacking syntax ... not supported").
    `emitCall`'s class-construction branch now calls the same
    `emitCallWithSpread` machinery every plain function call already used
    for `*args`/`**kwargs`, building a `pyrt::instantiate(ClassName, pos,
    kw)` runtime call. Verified for all three forms (positional-only,
    keyword-only, mixed) against CPython: `examples/class_construct_spread.py`.
  - **`str.rfind`/`str.index`/`str.rindex`**: surfaced as a real gap by
    pathlib's own path-splitting logic (only `str.find` existed before).
    Added to `runtime/pyrt.hpp`'s `K::Str` method dispatch using
    `std::string::rfind`/`find`, with `index`/`rindex` raising
    `ValueError: substring not found` on no match (matching CPython;
    `find`/`rfind` return `-1` instead).
  - **Class-based `typing.NamedTuple`** (`class Point(NamedTuple): x:
    int; y: int = 0`, the PEP 526-annotated alternative to the
    functional `namedtuple(...)`/`NamedTuple(...)` forms): a new
    `Codegen::expandNamedTupleClass`, structurally identical in design to
    `expandDataclass` - strips the `NamedTuple` base, collects PEP 526
    field declarations in order, and synthesizes the exact same real-
    tuple-semantics method set `expandNamedtupleAssign` builds for the
    functional form (`__init__`/`__repr__`/`__eq__`/`__iter__`/
    `__len__`/`__getitem__`/`_asdict`/`_replace`/`_make`/`_fields`/
    `_field_defaults`), UNLESS the user already hand-wrote that exact
    method themselves (matching real CPython's "only fill in what's
    missing" NamedTuple metaclass behavior) - so a NamedTuple subclass
    with extra hand-written methods (e.g. `def distance(self): ...`)
    works correctly, unmodified. One deliberate difference from
    `@dataclass`: a NamedTuple field WITH a default does NOT become a
    directly-readable class attribute (matching real CPython - the
    default only affects `__init__`'s parameter and `_field_defaults`).
    `__match_args__` is set too, so `case Point(x=3, y=4):` works. The
    functional `typing.NamedTuple('Point', [('x', int), ('y', int)])`
    (typed-tuple-list) and `typing.NamedTuple('Point', x=int, y=int)`
    (kwargs-as-fields) call shapes were also added to
    `expandNamedtupleAssign` (both route through the new
    `expandNamedTupleClass` internally after building a synthetic bare-
    annotation class body) - the field TYPE half of each is evaluated
    (so an invalid type reference still diagnoses) but otherwise
    discarded, matching this engine's project-wide type-hint-erasure
    policy. Verified against CPython: `examples/namedtuple_class.py`
    (fields, defaults, `_fields`/`_field_defaults`/`_asdict`/`_replace`/
    `_make`, iteration/`len`/indexing, equality against a plain tuple,
    extra user method, and `match`/`case` structural matching).
  - **`typing.TypedDict`** (both the functional
    `Movie = TypedDict('Movie', {'name': str, 'year': int})` form and the
    PEP 589 class-based `class Movie(TypedDict): name: str; year: int`
    form): deliberately NEVER turned into a real class at all - real
    CPython's own TypedDict "instances" are not a distinct runtime type;
    `Movie(name=..., year=...)` literally constructs and returns a plain
    `dict` (TypedDict exists purely for static type checkers - there is
    zero runtime representation difference or enforcement in real
    CPython either). Both forms are recognized structurally
    (`Codegen::expandTypedDictAssign`/`expandTypedDictClass`, called
    directly from `lowerClasses`'s per-statement loop in place of, not
    alongside, the ordinary ClassDef/ `lowerOneClass` pipeline) and
    synthesize a shared plain function (`buildTypedDictFactoryFn`):
    `def NAME(__typeddict_arg=None, **kwargs): return dict(**kwargs)` or
    `dict(__typeddict_arg, **kwargs)` if a positional "seed" mapping was
    given - exactly matching `dict(...)`'s own 0-or-1-positional-plus-
    kwargs calling convention. Field names/types are never read or
    validated (same type-hint-erasure policy); `total=`/`total=False` is
    accepted and ignored for the same reason real CPython never enforces
    required-ness at runtime either. A class-based TypedDict with a
    method or any other non-field-annotation statement is a hard,
    diagnosed error (matching real CPython's own restriction - TypedDict
    doesn't support methods at all). Verified against CPython:
    `examples/typing_module.py`'s `Movie`/TypedDict section (dict-literal
    construction via an annotated variable, keyword-argument
    construction via the class-as-factory).
  - **A full `typing` module shim** (`builtinShimModuleSource`'s new
    "typing" entry) - previously `from typing import ...` tried to
    transpile the REAL stdlib `typing.py` source file directly (no shim
    existed), which failed outright on syntax this engine's parser
    doesn't support (a trailing comma after `**kwargs: Any,` in a
    function signature; the PEP 695 `type X = Callable[..., Any]` type-
    alias statement). Since every type hint is fully erased at PARSE time
    in this engine (tokens are skipped and never even built into an
    expression AST node - see `parseTypeHintText`), the overwhelming
    majority of `typing`'s surface (`List`/`Dict`/`Tuple`/`Set`/
    `FrozenSet`/`Optional`/`Union`/`Any`/`Callable`/`Iterable`/
    `Iterator`/`Generator`/`Sequence`/`Mapping`/`ClassVar`/`Final`/
    `Literal`/`Annotated`/`NoReturn`/`Self`/`AnyStr`/... and more) only
    needs to resolve as a NAME at all for the (comparatively rare) case
    of being referenced OUTSIDE annotation position - each is bound to a
    tiny shared `_GenericAlias` object whose `__getitem__` just returns
    itself, so `List[int]`, deeply-nested `Dict[str, List[Optional[int]]]`,
    etc. all simply evaluate to the same erasure placeholder. Real,
    runtime-meaningful pieces are implemented for real, not stubbed:
    `NamedTuple`/`TypedDict` (see above, both forms), `TypeVar`/
    `ParamSpec` (real, minimal, introspectable objects), `Generic`/
    `Protocol` (real, minimal, ordinary - NOMINAL, not structural -
    base classes; the parser's existing PEP 695 generic-type-parameter
    erasure was extended to ALSO erase a subscripted base class like
    `Generic[T]`/`Protocol[T]`, so `class Stack(Generic[T]):` parses and
    behaves exactly like `class Stack(Generic):`), `runtime_checkable`/
    `final` (real identity decorators - `runtime_checkable` is a genuine
    no-op here since `Protocol` was never structural to begin with),
    `overload` (handled upstream - see next item - this binding only
    matters if `overload` itself is referenced as a plain value rather
    than applied as a decorator), `cast(typ, val)` (real identity
    function - exactly real CPython's own runtime behavior), `NewType`
    (returns a real identity-wrapper function with `__name__`/
    `__supertype__` set, matching real CPython). Disclosed, deliberate
    narrowings: `get_type_hints(...)` raises a clear
    `NotImplementedError` (there is no `__annotations__` or any other
    runtime-inspectable annotation metadata anywhere in this engine to
    honestly return - raising is strictly more honest than silently
    returning `{}`); `get_origin`/`get_args` always return `None`/`()`
    (no generic-subscript parameter information is ever retained, by
    design, to report). Verified against CPython on a comprehensive
    `examples/typing_module.py` covering every item above plus ordinary
    annotated functions/variables, `Union`/`Optional`/`Any` as plain
    values, a `Generic[T]` class, a `@runtime_checkable Protocol`, the
    `isinstance()` check against it, `@overload`, `cast`, `NewType`,
    `Final`, `Literal`, `TYPE_CHECKING`, and `ClassVar`.
  - **`@typing.overload` support**: a new `Codegen::stripOverloadStubs`
    pass runs once, very early (before `lowerClasses`/name registration),
    over the whole top-level statement tree (recursing into class bodies
    too, for overloaded methods) and drops every `@overload`-decorated
    `FunctionDef` ENTIRELY - never registered, never emitted - before
    anything else sees the file. This is correct, not a narrowing: real
    `@overload`-decorated stubs are never meant to run at all (idiomatic
    bodies are just `...`), only the final undecorated same-named
    definition is ever actually callable in real CPython too, so dropping
    the stubs reproduces the one and only observable behavior real code
    depends on - the real implementation remains the sole definition of
    that name, completely unaware any stub ever existed. (This engine
    still has no general "redefine the same top-level name multiple
    times" mechanism - that much broader feature was deliberately NOT
    attempted; `@overload` specifically doesn't need it.) Recognizes a
    bare `@overload` or a dotted `@typing.overload`/`@t.overload`-style
    access. Verified against CPython for both module-level function
    overloads and class-method overloads: `examples/overload_decorator.py`.
  - **`dict(**kwargs)` / `dict(**a, **b)` / `dict(existing, **extra)`
    argument-unpacking**: previously `dict`, like every other builtin,
    hard-rejected any `*`/`**` call-site unpacking ("argument-unpacking
    call syntax ... is only supported when calling a plain user-defined
    function by name, not in a builtin call"). `dict` specifically now
    has its own spread-aware code path in `emitCall` (reusing the same
    `pyrt::dictMergeInto` runtime helper the `{a: 1, **b}` dict-LITERAL
    merge syntax already used), supporting any left-to-right mix of a
    single leading positional mapping-or-pairs argument, literal
    `name=value` keywords, and `**expr` keyword-spreads, in the same
    "later wins" order CPython gives this form. (`dict(*args)`
    positional-unpacking is explicitly rejected with a clear diagnostic -
    real `dict()` itself never accepts more than one positional argument
    anyway, so there is no meaning to guess at.) This was needed to
    implement the TypedDict factory function above as a plain
    `**kwargs`-forwarding function, and is independently useful/correct
    for any ordinary user code doing the same thing. Verified against
    CPython: `examples/dict_spread_builtin.py`.
  - **Multi-element subscript syntax** (`obj[a, b]`, `obj[a, b, c]`,
    optionally with a trailing comma): previously only a single index
    expression (or a `start:stop:step` slice) was accepted inside
    `[...]` - `obj[a, b]` was a hard parse error ("expected ']' but found
    ','"). Real CPython desugars a comma-separated subscript index list
    into a single plain tuple argument to `__getitem__`/`__setitem__`/
    `__delitem__` (`obj[a, b]` really is exactly `obj[(a, b)]`) - fixed
    in `Parser::parsePostfix`'s `LBracket` branch by collecting
    additional comma-separated expressions into a synthesized
    `ExprKind::TupleLit` when a comma follows the first subscript
    element. Needed for real multi-dimensional-array indexing
    (numpy-style `arr[i, j]`) and, just as commonly in code this engine
    must transpile, multi-argument generic subscripts appearing OUTSIDE
    annotation position (`Literal["r", "w"]`, a runtime `X = Dict[str,
    int]` alias, `Callable[[int, str], bool]`). Deliberate, narrow
    Subsequent work added PEP 646 starred index forms (`obj[*indices]`,
    trailing commas, and ordinary/starred mixtures) and slice items inside
    extended tuple indices (`obj[1:3, *indices]`). `ExprKind::Slice` and
    `pyrt::K::Slice` retain bounds so a user-defined `__getitem__` receives
    the slice object; built-in read slices continue through the runtime
    slicing helper. Verified against CPython 3.15.2 in
    `examples/python315_starred_subscripts.py`. The broader subscript
    surface remains partial: complete extended-index store/delete target
    coverage, every diagnostic edge, the full `slice` API, and constant-slice
    identity are not yet fully verified. Representative user-defined
    `__getitem__`, `__setitem__`, and `__delitem__` cases are covered.
  - A bare `@runtime_checkable` class decorator (from the new `typing`
    shim) is now accepted as a real no-op alongside the pre-existing
    `@unique`/`@total_ordering` bare-decorator allowances in
    `expandDataclass`'s decorator-shape check.
  - Full regression suite re-run clean (**79/79 passing**, up from 74 -
    five new regression tests: `pathlib_module`, `class_construct_spread`
    [already counted in the 74], `namedtuple_class`, `dict_spread_builtin`,
    `overload_decorator`, `multi_index_subscript`, `typing_module`), with
    a clean `g++ -O3 -march=native -flto -Wall -Wextra` spot-check compile
    of the generated `typing_module.py` output (zero warnings).

- **`__new__` is now actually called, `cls()` is now callable inside a
  `@classmethod`, and `object`/`object.__new__`/`object()` are now real,
  working builtins** — three related gaps found by direct testing (no
  user ever reported them; found while auditing the `__new__`/`cls`/
  `object` triangle for hidden silent-correctness bugs) and fixed
  together since the fixes share the same mechanism:
  - **`__new__` dispatch** (`pyrt::instantiate`, runtime/pyrt.hpp): a
    class constructor call (`ClassName(args)`) previously NEVER looked
    for or called a user-defined `__new__` at all - it unconditionally
    allocated a blank instance and only ever ran `__init__`. This was a
    **silent-correctness bug**, not a compile error: e.g. the classic
    singleton pattern (`__new__` checking/setting a class-level
    `_instance` cache) silently produced the WRONG boolean result with
    no diagnostic of any kind. Fixed by making `instantiate` look up
    `__new__` through the class's MRO first (`pyrt::findMethod`); if
    found, it's called with `cls` (see the `cls`-is-a-string narrowing
    below) plus the constructor's own arguments, and its return value
    becomes `self`. Matching real CPython's own `type.__call__` rule,
    `__init__` is then only invoked if that returned value actually IS
    an instance of the class being constructed (checked via
    `pyrt::classIsA`) - a factory `__new__` that returns some unrelated
    object skips `__init__` entirely, exactly like CPython. A class with
    no `__new__` override anywhere in its MRO (the overwhelming majority)
    sees zero behavior change - verified via the full regression suite.
  - **`super().__new__(cls)` and `object.__new__(cls)`** (src/compiler/codegen.cpp
    `emitMethodCall`): the standard CPython idiom for a custom `__new__`
    to actually allocate the instance (`cls._instance =
    super().__new__(cls)`). Both are special-cased directly in codegen:
    `object.__new__(cls)` always performs a blank allocation (`object`
    itself is this engine's implicit, untracked root class - see
    `class Foo: ...`'s own base-list handling - so it has no real
    `__new__` body to call); `super().__new__(cls)` walks the MRO
    starting one step above the lexically-enclosing method's own class
    (reusing the exact same `pyrt::findMethodFromBase` mechanism an
    ordinary `super().method(...)` call already used, confirmed sound
    and reusable for this via a standalone `super()` dispatch test before
    this work began) looking for the next ancestor's own `__new__`,
    falling back to the same blank allocation if none exists (the common
    case). New permanent regression coverage: the classic singleton
    pattern (`examples`-style test), verified byte-for-byte identical to
    CPython (`creating` / `init called` printed twice / `True`).
  - **`cls()` callable inside a `@classmethod`** (`pyrt::callVal`,
    runtime/pyrt.hpp): the common "alternative constructor"/factory-
    method idiom (`@classmethod def make(cls): return cls()`) previously
    raised `TypeError: 'str' object is not callable` at runtime - a
    direct, previously-untested consequence of this engine's disclosed
    `cls`-is-a-plain-string narrowing (see section 8.11). Fixed with the
    lower-risk of the two considered options: rather than switching
    every `cls`-handling call site to a different `Val` representation,
    `callVal` now recognizes a plain string value that happens to name a
    REGISTERED class and dispatches to `pyrt::instantiate` with it - the
    same treatment a bare class name used as a value (`t = Foo; t()`)
    also now gets, fixing that case too as a side effect. `cls.SOME_ATTR`
    read access and `cls.SOME_ATTR = value` write access (needed by the
    singleton pattern's own `cls._instance` field) are also now wired up
    in `getAttr`/`setAttr`, mirroring the existing `K::Type` class-
    attribute-access branches exactly, just keyed off `cls`'s string
    representation - this directly unblocked the singleton pattern test
    above, which assigns `cls._instance` from inside `__new__`. Disclosed
    trade-off (unchanged from the pre-existing narrowing): an unrelated
    plain string value that happens to exactly equal a user class's name
    is now also "callable"/attribute-accessible as if it were that class
    - a narrow divergence from CPython, accepted in favor of not
    auditing/rewriting every classmethod `cls`-handling site.
  - **`object` builtin**: `object` as a bare name/value, `object()`
    (returns a fresh, blank, distinct instance - two separate calls
    compare non-identical, matching CPython), `object.__new__(cls)` (see
    above), and `isinstance(x, object)` (unconditionally `True` for every
    value this engine has, matching real Python's implicit universal
    base class - the subject expression is still evaluated for its side
    effects, just the truthiness is hardcoded) are all now supported.
  - All three fixes verified byte-for-byte against CPython with new,
    permanent ad-hoc tests before being folded into the mental model
    above; full regression suite re-run clean (**79/79 passing**, zero
    regressions), and the generated code still compiles warning-free
    under `g++ -O3 -march=native -flto -Wall -Wextra`.
  - While investigating this area, also confirmed (and fixed stale
    documentation for) `except*`/`ExceptionGroup`, `match`/`case`,
    complex number literals, multiple inheritance, `@classmethod`/
    `@staticmethod`/`@property`, and `@dataclass` are ALL already
    correctly implemented and passing their respective regression tests
    - several far-older punch-list bullets elsewhere in this document
    still incorrectly listed them as unsupported (stale leftovers from
    earlier points in this project's history that were never updated
    when those features were actually implemented in later sessions);
    those bullets have now been corrected in place (see section 11.4/
    11.5) rather than left to mislead a future reader.

- **Real Windows x64 cross-compilation (`pytocppiler build/run --windows`), fully
  verified by actually running the result, not just compiling it** - see
  section 6.1 for the full writeup. Summary: `--windows` cross-compiles
  the generated C++ via the MinGW-w64 toolchain
  (`x86_64-w64-mingw32-g++`) into a genuine, statically-linked (no DLL
  dependencies to redistribute) Windows PE32+ `.exe`, and `pytocppiler run
  --windows` executes it immediately via `wine` when available (falling
  back to a clear "built but not run - no wine on PATH" note rather than
  silently skipping or faking execution). Required NO changes anywhere in
  `runtime/pyrt.hpp` or the codegen output itself - the runtime was
  already portable standard C++23 (no POSIX-only headers/syscalls in the
  hot paths) - confirmed by the fact that every one of the 79 existing
  examples cross-compiled and ran correctly on the very first attempt.
  New permanent regression suite, `tests/run_tests_windows.sh` (parallel
  to the existing `tests/run_tests.sh`, same byte-for-byte-vs-CPython
  methodology, same 79-example corpus, with Wine's CRLF console line
  endings normalized before comparison): **79/79 passing**. Also
  confirmed both optimization profiles (`-O2 -flto` portable,
  `-O3 -march=native -flto -funroll-loops` fastest) cross-compile and run
  correctly, and that `-march=native` correctly detects the BUILD
  machine's own CPU features even when cross-compiling for a different
  target OS (GCC's `-march=native` reads the host's CPUID regardless of
  target). Disclosed narrowing: this is verified via Wine, the best
  available verification in a Windows-hardware-less sandbox, not literal
  Windows hardware - see section 6.1's full disclosure.
- **CRLF (`\r\n`) line endings silently broke blank-line/indentation
  handling — a real, previously-undetected correctness bug, now fixed.**
  This project's source files are all read in binary mode (deliberately
  preserving exact on-disk bytes - needed for `pyrt.hpp`'s own verbatim
  embedding into generated output), so a `.py` file saved
  with Windows-style CRLF line endings reached the lexer with every
  physical line still ending in a literal `\r` byte before its `\n`.
  `Lexer::handleLineStart`'s blank-line check only looked for a bare
  `peek() == '\n'` right after its leading-whitespace-skip loop (which
  only consumes `' '`/`'\t'`, never `'\r'`) - so a blank line between two
  statements at the same indentation, when CRLF-terminated, was wrongly
  treated as real, zero-indented content instead of being skipped,
  producing spurious `Dedent`/`Indent` tokens and a bogus "unexpected
  indentation" parse error on otherwise completely valid, CPython-
  accepted source (reproduced directly: a `def` with a blank line before
  its final statement, CRLF-saved, failed to parse at all). Fixed with a
  new `normalizeNewlines` helper (`include/pytocppiler/lexer.hpp`) that converts both
  `\r\n` and lone `\r` to plain `\n` - matching CPython's own "universal
  newlines" text-mode file reading exactly (CPython normalizes every line
  ending, including ones embedded inside multi-line/triple-quoted string
  literals, the instant a `.py` file is opened) - applied once, at every
  point raw-read bytes are about to become either lexer input or
  diagnostics-engine source text (the main entry file in `main.cpp`, an
  imported module file in `codegen.cpp`'s `lowerOneModuleFile`; the
  `builtinShimModuleSource` stdlib-shim path needs no normalization,
  since its hardcoded source text is already plain-LF C++ string
  literals). This also incidentally fixed a second, more cosmetic bug: a
  diagnostic's displayed source-line snippet (`DiagnosticEngine::
  lineText`) used to include the line's trailing `\r` verbatim, which a
  terminal renders as a literal carriage-return control character,
  visually corrupting the error display. Verified end-to-end: a CRLF-
  converted copy of `examples/mastertest.py` (every byte-level `\n`
  replaced with `\r\n`) now transpiles to byte-for-byte identical
  generated C++ as the normal LF version, compiles, and produces output
  that still matches real CPython exactly; a new permanent regression
  fixture, `examples/crlf_line_endings.py` (saved with real, literal
  CRLF bytes on disk, verified by byte-count), specifically exercises
  blank lines inside indented function/class/if-elif-else bodies, a
  multi-line triple-quoted string, and comments, under CRLF, and is
  included in the standard `tests/run_tests.sh` corpus going forward.
  Full regression suite re-verified clean after this fix: **81/81
  passing** (the pre-existing 81, confirmed zero regressions, plus the
  new CRLF fixture making 82 total examples).
- **Compile-time `UnboundLocalError` detection — a real, previously-
  undetected correctness gap, now fixed.** Reading a local variable on a
  code path that executes before any assignment to it ever ran used to
  either silently read a stale default value, or (when the same name also
  shadowed a real module-level global without a `global` declaration)
  crash with a wrong, confusing error (`TypeError: unsupported operand
  type(s) for +: 'NoneType' and 'int'` on `x += 1`) instead of CPython's
  own clean `UnboundLocalError`. Fixed with a companion-bool-flag
  mechanism: every ordinary function-local gets a `bool __ub_<name> =
  false` C++ local (declared in `declareIfNeeded`, skipped for module
  scope), flipped to `true` by a new `markBound()` helper after every
  write, and checked by a new `checkedRead()` helper before every read
  (emitting `pyrt::requireBound(__ub_<name>, v_<name>, "<name>")`, a new
  templated `runtime/pyrt.hpp` function that raises
  `UnboundLocalError: cannot access local variable '<name>' where it is
  not associated with a value` — matching CPython's exact message — when
  the flag is false, else returns the value by reference unchanged). A
  At this historical point, the new `isBoundTracked()` helper centralized
  exclusions for local-only tracking: module scope,
  function parameters/`*args`/`**kwargs`, a name that's actually
  `global`/`nonlocal` in the checked scope (routed to a different C++
  scope's own storage via the existing `resolveOwnerScope` mechanism - a
  real bug caught and fixed mid-implementation, before it ever shipped:
  the first version of this check only excluded module scope, which would
  have wrongly flag-tracked a `global`/`nonlocal` name against a flag that
  was never declared), a nested `def`'s own closure-cell name, and a
  bespoke new `noBoundTracking` scope flag for the one throwaway, non-
  function `ScopeNode` in the codebase that intentionally populates
  `locals` without ever running `declareIfNeeded` over it (the enum/class-
  attribute evaluation scope - this was also a real bug caught and fixed
  during implementation: an enum member alias, e.g. `CRIMSON = 1` right
  after `RED = 1`, compiles to a bare reference to the canonical member's
  name, which was wrongly getting the bound-check treatment and referenced
  a `__ub_RED` flag that was never declared, breaking every enum with a
  value alias). Wired into every write/read site that touches a plain
  local: assignment (plain, tuple/star-unpack, chained), augmented
  assignment (all four codegen branches - native-bitwise, native-shift,
  overflow-checked arithmetic, dynamic fallback), `for`-loop and
  comprehension targets (including their specialized `range()` loops,
  found to be unwired on first test and fixed), the walrus operator, and
  the generic plain-Name-as-value read path (`with ... as name:` needed no
  separate wiring at all - it desugars to a plain assignment, already
  covered). Verified against real CPython for both known failure shapes
  (a local-only premature read, and the `x += 1`-shadows-a-global shape)
  — both now raise byte-for-byte identical `UnboundLocalError` text and
  exit code. A dedicated differential-test fixture,
  `examples/unbound_local_error.py`, covers both failure shapes plus a
  battery of legitimate bound-before-read patterns (loop accumulators,
  if/else branch-then-merge, comprehensions, `nonlocal`-based closures,
  `except ... as e:`, `with ... as`) specifically to catch false-positive
  `UnboundLocalError`s, and is now part of the standard
  `tests/run_tests.sh` corpus. Full regression suite re-verified clean
  after this fix: **84/84 passing** (the pre-existing 83, confirmed zero
  regressions, plus this new fixture). Subsequent module-global binding-state
  work added separate `NameError` flags for tracked module storage; see the
  later module-global entry near the end of this changelog for current scope.
- **`del <name>` (plain local-variable unbinding) — a disclosed, long-
  standing non-goal, now implemented for the common case.** Previously a
  clear compile-time diagnostic ("not supported yet"), since real
  dynamic unbinding would need a runtime "is this bound?" check on every
  variable read - which the `UnboundLocalError`-detection work directly
  above this entry now provides for free: every ordinary function-local
  already carries a `bool __ub_<name>` bound flag, so `del x` simply
  reuses it, flipping the flag back to `false` (after first re-checking
  it via the same `checkedRead`-style guard an ordinary read uses -
  verified against CPython that `del`-ing an already-deleted/never-yet-
  assigned name itself raises `UnboundLocalError`, not a silent no-op or
  some other error). A later re-assignment rebinds the name completely
  normally afterwards (ordinary `markBound`), since the underlying
  native/`pyrt::Val` storage is never actually destroyed - this is pure
  flag bookkeeping, exactly matching this engine's existing "every local
  hoisted once to function top" design. In this original local-only
  implementation, plain-name deletion was scoped to ordinary
  function-locals; module-global flags were added in a later change (see
  the current module-global entry below). Parameters/`*args`/`**kwargs`,
  `nonlocal` names, and nested `def` names were and remain outside this
  local flag mechanism. Verified byte-for-byte against
  real CPython for: delete-then-read, a double `del` on the same name,
  `del` before any assignment ever ran, multiple comma-separated targets
  in one `del` statement, deleting a loop accumulator after the loop, and
  deleting inside an `if` block - see the new `examples/del_name.py`
  fixture. Full regression suite re-verified clean: **85/85 passing**
  (the pre-existing 84, confirmed zero regressions, plus this new
  fixture).
- **Documentation correction: explicit `raise X from Y` exception
  chaining was stale-documented as "silently discarded".** Auditing
  section 8.3's exception-handling narrowing list against the actual
  current code (and a direct CPython differential test) found this claim
  no longer matched reality - `pyrt::PyException` already has a real
  `cause` field, `emitRaiseCause` already wires it up at every `raise ...
  from ...` site, and a two-level chained `try`/`except`/`raise-from`
  test (`e.__cause__`, `str(e.__cause__)`,
  `type(e.__cause__).__name__`) matched CPython byte-for-byte - this had
  evidently already been fixed in an earlier session (the
  `exception_args_tuple.py` changelog entry elsewhere in this section
  already describes chaining as working) but this specific narrowing
  bullet was never updated to say so. Corrected to describe the real,
  verified-working behavior, and to precisely name what's genuinely
  still missing instead: CPython's *implicit* `__context__` auto-
  chaining (setting `__context__` to whatever exception was already
  being handled when a new one is raised with no explicit `from` at
  all) - confirmed via a second differential test to actually be absent
  (reads back `None` where CPython would show the chained exception).
  Documentation-only change, no code touched, no regression impact.
- **Comprehension-embedded lambda per-iteration freshness — previously a
  disclosed gap, now implemented.** A `lambda` written directly inside a
  list/set/dict comprehension or generator expression's element/key/value
  expression, an `if` filter, or the iterable itself — e.g. `{i: (lambda
  i=i: i*i) for i in range(5)}` — used to be hoisted into a **single
  shared closure instance created once, before the comprehension's
  generated loop even started running**, instead of being recreated fresh
  on every relevant pass through it; this broke the common `lambda i=i:
  ...` default-argument-freezing idiom specifically when used inside a
  comprehension (every produced closure wrongly ended up sharing the same
  frozen value, or in some shapes hit a hard `TypeError` reading an
  unassigned slot). The root cause: `hoistLambdasInExpr`'s lambda-hoisting
  pre-pass always bubbled a hoisted lambda's synthetic `def` up to the
  nearest enclosing *statement*'s sibling list, which executes exactly
  once outside the comprehension's own generated loop - there was no
  per-comprehension-iteration statement slot to hoist into instead,
  because `Expr` is defined before `Stmt` in `include/pytocppiler/ast.hpp` (a
  comprehension node is an `Expr`, so it couldn't yet hold its own nested
  `std::vector<Stmt>`).
  - **The fix**: `struct Stmt;` is now forward-declared ahead of
    `CompClause` in `include/pytocppiler/ast.hpp` (the exact same forward-declaration
    pattern `MatchCase::body` already used further down the same file),
    letting `CompClause` gain two new slots - `iterHoisted` (lambdas
    hoisted out of a clause's `iter` expression, re-run every time that
    clause is (re-)entered) and `condHoisted` (parallel to `conditions`;
    `condHoisted[i]` re-runs immediately before `conditions[i]` is
    tested, on every pass through the clause) - and `Expr` gain two more
    - `elementHoisted`/`dictValueHoisted` (re-run immediately before the
    result element/dict-value expression is evaluated, the innermost
    point of the generated nested loop). `hoistLambdasInExpr`'s
    comprehension-handling branch was rewritten to route each lambda it
    finds into the correct one of these new slots instead of the
    enclosing statement's sibling list. `emitComprehension` was then
    extended with a small `emitHoisted` helper (`emitStmt` on each
    hoisted def) called at exactly the four matching points in its
    generated-code assembly: right before evaluating a clause's `iter`
    (both the plain path and the specialized `range()` fast path, which
    short-circuits straight to evaluating `iter`'s call arguments without
    going through `cl.iter` as a whole expression), right before testing
    each `if` filter, and right before evaluating the element/dict-value
    expression.
  - **Scope-aware analysis**: comprehension-positioned hoists are routed to
    the lexical scope where they execute. The leftmost iterable belongs to
    the enclosing scope; later iterables, filters, targets, and result
    expressions belong to that comprehension's implicit scope. The scope
    preparation pass creates `ScopeNode`s for eager comprehensions before
    local/free-reference analysis, and `collectLocalsOne`, `collectFreeRefs`,
    and `inferAll` route hoisted lambda-def statements through those nodes.
    `resolveCaptures` then handles closures over comprehension targets with
    the same shared-cell machinery as function locals. Walrus targets are
    deliberately recorded in the nearest real function/module scope rather
    than in the synthetic comprehension scope.
  - **Verified byte-for-byte against CPython** for: a plain list/dict/set
    comprehension and a generator expression, each with a frozen-default
    lambda; a comprehension with multiple `for` clauses plus an `if`
    filter that both reference frozen variables; a lambda nested inside
    another lambda inside a comprehension; a comprehension nested inside
    another comprehension's element; a lambda default hidden inside the
    `if` filter expression itself; the frozen-default-vs-live-closure
    split (one parameter frozen via a default, a different outer variable
    read live through an ordinary closure in the same lambda, matching
    CPython's exact behavior); and the whole battery repeated one level
    deeper inside a real function body instead of at module level - all
    in the new permanent fixture `examples/comprehension_lambda_freshness.py`
    (9 scenarios). One unrelated, pre-existing, still-open narrowing
    surfaced while probing this area and confirmed NOT a regression (it
    reproduces identically with zero comprehension involvement): this
    engine cannot hash a function/closure value at all, so `{some_lambda}`
    (a lambda in a `set` literal) or using a lambda as a dict key raises
    `TypeError: unhashable type: 'function'`, just like it would for a
    lambda placed in a set with no comprehension anywhere nearby - left
    as a separate, disclosed gap, out of scope for this fix. Full
    regression suite re-verified clean: **86/86 passing** (the pre-
    existing 85, confirmed zero regressions, plus this new fixture).
- **Implicit exception `__context__` auto-chaining (PEP 3134's implicit
  half) — previously a disclosed gap (see the 8.3 narrowing bullet, now
  corrected above), now fully implemented.** See that bullet for the
  complete design writeup (new `PyException::context` field, thread-local
  `handledExceptionStack()`, `HandledExceptionGuard` RAII guard wired
  into every generated `except`/`except*` clause body in `emitTry`,
  `attachImplicitContext` called from all three "root" exception-
  construction points, `excToVal` updated to surface `context` as
  `__context__` the same way it already surfaced `cause` as `__cause__`).
  While implementing this it also surfaced (and fixed) a closely-related
  pre-existing gap in the OLD `raise e` (bare re-raise-by-name) codegen
  path: it always discarded `e`'s own pre-existing `__cause__` when no
  explicit `from` was given at the re-raise site, instead of preserving
  it the way CPython does (re-raising by name still re-raises the SAME
  logical exception, whose `__cause__` doesn't just vanish) - fixed via a
  new `valOwnCause` helper, distinct from the existing `valToExcCause`
  (which treats its argument as becoming the NEW cause, the semantics
  needed for `from Y`, not "read this value's own existing cause").
  Verified against real CPython 3.13 across 10 scenarios, all matching
  byte-for-byte - permanent fixture
  `examples/implicit_exception_context.py`. Full regression suite
  re-verified clean: **87/87 passing** (the pre-existing 86, confirmed
  zero regressions, plus this new fixture).
- **CPython 3.13 grammar audit additions:** augmented slice assignment
  (`target[start:stop:step] += rhs`) now stores the slice target explicitly
  in the AST and lowers it with container/bounds evaluated once, followed
  by slice-read, RHS, operation, and slice-write in Python order. List
  `+=` extends from any iterable, and extended slices retain their exact
  length check. `print` is no longer tokenized as a keyword; ordinary calls,
  shadowing, and `*args`/`**kwargs` now use the normal identifier/call paths.
  Legacy `u`/`U` string prefixes and dotted class-pattern syntax are also
  accepted. Regressions: `examples/aug_assign.py`,
  `examples/print_identifier.py`, `examples/print_identifier_binding.py`,
  and `examples/dotted_class_pattern.py`.
- **CPython 3.15 grammar audit (latest stable checked 2026-11-06):** built
  CPython 3.15.2 from the official source archive and used it as a parser /
  differential oracle. Implemented PEP 798 unpacking in list/set/dict
  comprehensions and generator expressions (`[*items for ...]`,
  `{*items for ...}`, `{**mapping for ...}`, `(*items for ...)`, and bare
  call arguments such as `sum(*items for items in groups)`). Dict unpacking
  in generator expressions is rejected. Async `for` comprehension clauses
  are also lowered; set/list spreads expand via the runtime iterable path
  and mapping spreads use the existing dict-merge helper.
  Implemented PEP 810's soft-keyword `lazy import` and `lazy from ... import`
  syntax, while explicitly retaining the eager/transpile-time import
  semantics described in section 8.12. The parser validates PEP 810's
  function/class/try-suite and `*`/`__future__` restrictions. Regression
  coverage: `examples/python315_unpack_comprehensions.py`,
  `examples/python315_lazy_imports.py`, and
  `tests/run_python315_syntax_tests.sh`. The checksum-pinned build helper is
  `tests/bootstrap_cpython315_oracle.sh`; recheck the official release page
  before moving the grammar target forward. The main test runner accepts a
  `PYTHON` override and skips these `python315_*` examples on older CPython
  versions rather than treating their expected syntax errors as regressions.
- **Module-global binding-state checks — implemented in the pure-C++ path.**
  Generated module storage is still hoisted for C++ visibility, but tracked
  module-variable names now get a `pyrt_global_bound_<name>` flag that starts
  false and is set by the source binding statement. Reads through module
  storage call `pyrt::requireGlobalBound`, producing `NameError` before the
  binding executes and after tracked `del`; assignments inside a function
  with `global name` update the same flag. Integrated the flag with ordinary
  assignments, destructuring, chained/augmented writes, loop and
  comprehension targets, walrus expressions, and tracked module/global
  deletion. Added `examples/module_global_binding.py` for early module and
  function reads, global writes, deletion, and rebinding. The complete
  101-example differential corpus passed against the pinned CPython 3.15.2
  oracle in sequential batches; the expanded fixture also passed separately.
  This covers names with generated module storage, not every Python global:
  direct top-level free-function names and lowered class names still use
  special representations, and undefined identifiers are generally rejected
  during transpilation rather than looked up dynamically at runtime.

---

## 11. Verified gaps and closed-issue history (tracked by severity)

This section combines the current, verified CPython compatibility gaps with
its fix history. **Struck-through entries are closed**; unstruck bullets or
sub-bullets are still-open narrowings. Every claim was checked against a
real build and, where relevant, compared with CPython rather than inferred.
The actively open scope is summarized in section 9 and the deliberate
large-area exclusions in section 11.5.

The historical issues are grouped by how commonly they occur and by their
original severity. Closed items retain the exact failure mode and fix for
regression context; open items identify whether they reject at compile time,
raise a runtime error, or risk a wrong result.

**Scope note:** a heading such as “all currently fixed” applies only to the
tracked issues listed in that subsection. It does not mean that all Python
language features, CPython behavior, or standard-library modules are
implemented. See sections 9, 11.3, and 11.5 for remaining limitations.

### 11.1 🔴 Correctness bugs (silently wrong — all currently fixed)

These don't error at all; they compile and run, but produce an answer that
differs from CPython. These are always prioritized above new-feature work,
since the project's standing rule is "never silently miscompile." As of the
most recent pass, every bug found in this category has been fixed and
verified — this section is kept as a detailed record for posterity and to
document the exact mechanisms, in case a related regression ever
resurfaces.

- ~~**Call-site argument binding silently accepted invalid shapes**~~ —
  **FIXED** (found while adding `/`/`*` positional-only/keyword-only
  marker enforcement). `f(1, 2, 3)` against `def f(a, b):` silently
  dropped the third argument instead of raising `TypeError: f() takes 2
  positional arguments but 3 were given`; `f(1, b=2, c=3)` silently
  ignored the unmatched `c=3` instead of raising `TypeError: f() got an
  unexpected keyword argument 'c'`; `f(1, 2, a=5)` silently let the
  keyword value lose to the positional one instead of raising `TypeError:
  f() got multiple values for argument 'a'`. Root cause: the original
  per-parameter binding loop only ever checked "is there a positional slot
  for me, else is there a matching keyword, else use my default, else
  error" for each parameter in isolation - it never validated the overall
  call shape (total positional count vs. the function's real arity, or
  leftover unmatched keyword names) at all. Fixed via a full rewrite
  implementing CPython's actual binding algorithm with its exact error
  precedence and message wording - see section 8.4 and section 10's
  changelog entry for the complete writeup, and `examples/arg_binding.py`
  for the regression coverage (verified byte-for-byte against `python3`
  for every error case, plus the full existing regression suite. A
  benchmark was checked when this change was made; that historical
  observation is not a current timing claim (see section 4). The native
  `_fast` call overload for ordinary functions was not changed.
- ~~**`for i in range(...)`: the loop variable held the wrong value after
  the loop ended**~~ — **FIXED** (found via adversarial testing while
  hardening the lambda/first-class-function feature area, unrelated to the
  lambda work itself — this was a pre-existing, previously undetected,
  broad correctness bug). A plain `for i in range(5): pass`
  followed by `print(i)` printed `5` instead of CPython's `4`: the
  "range fast path" codegen used the Python loop variable itself as the
  raw C++ `for`-loop counter (`for (var = lo; var < hi; var += step)`),
  which — exactly like a bare `for (int i=0;i<5;i++)` in C++ — leaves the
  variable holding the one-past exit-condition value after the loop ends
  normally, whereas real Python leaves it bound to the *last successfully
  iterated* value. This affected **every** `for ... in range(...)` loop
  whose variable was read after the loop body (a fully legal, common
  Python idiom), and silently broke the `lambda i=i: ...`/`def f(i=i):
  ...` loop-variable-freezing idiom for the exact same reason. Fixed by
  using a separate loop counter and assigning each successful value into
  the Python variable at the top of each iteration's body — mirroring the
  technique the comprehension range-specialized loop already used. The
  original counter was native `int64_t`; after BigInt support was added,
  the current loop counter and bounds use `pyrt::BigInt`, preserving Python's
  unbounded `range()` semantics while keeping the loop variable separate.
  Verified against CPython with `print()`-after-loop tests for ascending,
  descending, and stepped ranges, plus the full regression suite. The
  benchmark checked then is not a current performance guarantee (section 4).
- ~~**A `def`/`lambda` parameter default that reads an outer variable of
  the same name (e.g. `def f(i=i):`, `lambda i=i: ...`) always evaluated
  to `None`**~~ — **FIXED** (found via the same adversarial testing pass).
  The default-value expression was evaluated using the
  parameter's *own* just-declared (and not-yet-assigned) local variable
  instead of the outer one, because this engine's C++ identifier naming
  does not distinguish by scope depth (a parameter named `i` and an outer
  variable named `i` both compile to the identical C++ name `v_i`, and the
  parameter's own `pyrt::Val v_i;` declaration shadows the outer one for
  the rest of that block in plain C++ scoping) — so `i=i` silently read
  the parameter's own always-`None` slot instead of the real outer value,
  crashing most callers with `TypeError: unsupported operand type(s) for
  *: 'NoneType' and 'NoneType'` the moment the default got used. Fixed by
  evaluating every default-value expression into a uniquely-named
  temporary *before* declaring any of that function's own parameter
  locals, so the outer name is read while still unshadowed. This alone
  fixed the crash, but a **follow-up fix** closes the
  idiom's deeper semantic gap too: this engine normally evaluates default
  values **per call** rather than once at definition time (a disclosed
  simplification — see section 9, item 3), which happened to still produce
  the *wrong number* (not a crash) for `i=i`-style closures created
  directly at true module top level specifically, because a Python
  module-level variable compiles to a genuine C++ global, and `[=]`
  lambda-capture is a complete no-op for globals (only automatic/local
  variables get captured) — so every call kept re-reading the *live,
  currently-mutating* global instead of a frozen per-closure snapshot.
  Fixed by having every nested-closure-creation site (`lambda`-hoisted or
  a plain nested `def`, anywhere - module level or inside a function)
  evaluate each parameter default exactly *once*, at the precise moment
  that specific closure instance is constructed, and freeze the result
  into the closure via an explicit init-capture (`[=, __t = __t]`) instead
  of recomputing it fresh inside the closure's body on every call - this
  now matches CPython's actual default-evaluation timing exactly for every
  closure instance, not just as an accidental side effect of local-vs-
  global C++ capture semantics. (Plain top-level `def`s were outside this closure-specific fix at the
  time; their separate per-call timing gap was later closed with module-
  level default slots, covered by `examples/top_level_default_semantics.py`
  and section 9, item 3.)
  A separate comprehension-lambda freshness gap was discovered later and
  subsequently fixed; see section 11.3 and
  `examples/comprehension_lambda_freshness.py`.
  Verified: the idiom now works correctly as a plain statement inside a
  `for`/`while` loop body at **both** true module top level and nested
  inside a function (previously only the function-nested case worked) -
  see `examples/loop_capture.py` and `examples/nested_def_in_block.py` -
  plus the full regression suite. The benchmark was checked when this
  change was made, but that historical check is not a current timing claim
  (see section 4); the change only touches closure/lambda creation, not
  the top-level fast path.
- ~~**A `def` nested inside an `if`/`for`/`while` block (not directly in a
  function or at the true top level) crashed the C++ compiler the moment
  it was called**~~ — **FIXED** (found via the same
  adversarial testing pass; a pre-existing, previously undetected gap, not
  something the lambda work introduced). E.g. `if x > 0:\n    def g():
  ...\n    print(g())` failed with `'fn_g_fast' was not declared in this
  scope`. Root cause: this engine distinguishes a true top-level `def`
  (emitted as a plain, maximally-fast free C++ function, optionally with a
  monomorphized `_fast` native overload) from one nested inside another
  function or inside a `lambda` (emitted as a local `std::function`
  closure variable) purely by "is its owning scope the module scope?" —
  but a `def` nested inside a conditional/loop block *at module level* is
  still owned by the module scope (collectLocalsOne correctly resolves
  names through such blocks), so it was indistinguishable from a true
  top-level `def` for this check, even though only an *actual* top-level
  statement is ever emitted as a free function (`emitTopLevelFunction`
  only scans `prog.stmts` directly, never descending into nested blocks) —
  every such nested-in-a-block `def` was always correctly emitted as a
  closure variable, but call sites and bare-name value references still
  tried to call/reference the free-function name that was never generated.
  Fixed by adding an explicit `topLevelStmt` flag (true only for a def
  that's a *direct* statement in its owning scope's own statement list,
  false for one reached only by recursing into a nested block's body) and
  gating every "treat this as a free top-level function" dispatch point —
  call sites, bare-name value references, and the whole-program fast-path
  monomorphization pass itself (which otherwise could have inferred a
  native return kind for a call that actually emits a `pyrt::Val`-typed
  generic closure call, a latent type-mismatch risk) — on this flag in
  addition to the existing "owning scope is the module" check. Verified:
  `def` nested directly inside `if`/`for` at module level now compiles and
  runs identically to CPython, including when the nested def itself has a
  self-referencing default (`def f(i=i):`) and when it's stored into and
  called back out of a list — plus the full regression suite. A benchmark
  was checked at the time; that historical result is not a current
  performance guarantee (see section 4).
- ~~**f-string self-documenting `=` specifier**~~ — **FIXED**: `f"{expr=}"`
  now prints the exact source text (including whitespace) up to and
  including the `=`, followed by the value, matching CPython exactly
  (`!conv`/`:format_spec` overrides respected). See
  `examples/fstring_debug.py`.
- ~~**Tuple/list-unpack length was never validated**~~ — **FIXED**: found
  while implementing starred-unpack. `a, b = [1, 2, 3]` (too many values,
  no star) used to **silently succeed** (`a=1, b=2`, extra element
  dropped) instead of raising `ValueError: too many values to unpack
  (expected 2)` like CPython — a true silent-wrong-answer bug, not just a
  missing feature. A related, less severe divergence was found alongside
  it: `a, b, c = [1, 2]` (too few values) did raise an error, but the
  wrong one (`IndexError: list index out of range` instead of CPython's
  `ValueError: not enough values to unpack (expected 3, got 2)`). Both are
  now fixed: every tuple/list-unpack destructure (plain assignment,
  chained assignment, nested patterns, `for`-loop targets, and
  comprehension `for`-clause targets) now runs through new
  `pyrt::unpackExact`/`pyrt::unpackStar` runtime helpers that materialize
  the source once and validate its length up front, raising CPython's
  exact `ValueError` wording for both the too-many and too-few cases. See
  `examples/starred_unpack.py` (covers the non-error happy paths; the
  three error-message cases were verified manually against `python3`'s
  stdout/stderr/exit-code - not added as a formal `examples/` regression
  test since this engine only prints the single `ValueError: ...` message
  line on an uncaught error, not CPython's full traceback with
  file/line/caret, per the disclosed limitation in section 9, item 8).
- ~~**Native 64-bit integer arithmetic silently wrapped on overflow
  instead of raising**~~ — **FIXED, THEN SUPERSEDED**. Before BigInt
  support, Python `int` values were represented as fixed-width `int64_t`,
  so cases such as `2**63` and `9223372036854775807 + 1` could silently
  wrap. A temporary hardening pass routed those operations through checked
  helpers and raised `OverflowError`; that prevented wrong answers but was
  still not Python's arbitrary-precision behavior. The BigInt implementation
  below superseded that workaround. The remaining fixed-width helpers are
  not the ordinary representation for Python `int` values, which stay in
  `pyrt::Val` and promote when necessary. Historical benchmark observations
  from either intermediate implementation are not current guarantees; see
  section 4.
- ~~**`int` was fixed-width 64-bit (`OverflowError` on overflow), not real
  arbitrary-precision Python `int`**~~ — **FIXED**: `pyrt::Val` gained a
  `K::BigInt` variant (`pyrt::BigInt`, sign-magnitude with base-2³² limbs).
  Python integer operations use checked int64-sized cases and promote
  overflowing results to BigInt; results that fit again normalize to the
  compact int64-backed `K::Int` payload. Arithmetic, comparisons, hashing,
  string/repr and numeric formatting, mixed int/float arithmetic,
  `bin()`/`hex()`/`oct()`, dict/set keys, and oversized decimal/hex/octal/
  binary literals are covered by differential regressions, including
  `2**100`, `10**50`, `factorial(50)`, `1 << 100`, and oversized integer
  strings (see `examples/bignum.py` and `examples/bignum_edges.py`).
  **Current representation boundary:** Python `int` locals, parameters, and
  return values remain `pyrt::Val`, even when the current value fits int64.
  `SKind::Int` is deliberately excluded from raw native C++ storage so
  reassignment and runtime growth can promote without changing a variable's
  type. The native function overload currently supports proven `float` and
  `bool` kinds only; functions that rebind parameters retain the generic
  fallback. Older notes about `isSelfCompoundingGrowth`, self-recursive
  multiplicative-growth exclusions, or native-int overflow limitations
  described an earlier design and no longer apply.
  Also fixed along the way, found via the same differential-testing pass:
  `type(x) is int`/`type(x) is float`/`type(x) is str`/`type(x) is bool`
  always returned `False` (even for an ordinary small int) because a bare
  `int`/`float`/`str`/`bool` builtin name used as a plain value (not
  immediately called) compiled to a wrapped-closure `Func` value rather
  than the `Type` value `type()` itself returns — so an identity check
  between the two could never match, regardless of bignum involvement at
  all. Fixed by making those four specific builtin names compile to a real
  `Type` value instead, and teaching `pyrt::callVal` to dispatch a call on
  that `Type` value to the matching conversion (`toIntConv`/etc.) — so
  `type(5) is int` now correctly returns `True` *and*
  `sorted(xs, key=int)`-style usage keeps working unchanged.

### 11.2 🟠 Runtime-error gaps found and closed

The following issues once failed at runtime despite CPython succeeding; each
is now fixed. They remain here as regression history, not as current
unsupported behavior.

- ~~**`%`-formatting with a tuple of multiple values**~~ — **FIXED**:
  `"%s and %s" % ("a", "b")` now formats correctly; both the single-value
  and tuple-of-values forms work. See section 8.6.
- ~~**`str.format()`**~~ — **FIXED**: `"{} and {:.2f}".format(5, 3.14)`,
  positional index reuse (`"{0} {1} {0}"`), and keyword fields
  (`"{name}".format(name=...)`) all work. See section 8.6.
- ~~**Nested subscript assignment fails to even *compile***~~ — **FIXED**:
  `grid[0][0] = 9` produced a hard C++ compile error (`cannot bind
  non-const lvalue reference ... to an rvalue`) whenever the container
  expression wasn't a plain variable. Root cause: `setItem`/`delItem`/
  `setSliceVal`/`delSliceVal` took their container by non-const `Val&` for
  no real reason (they only ever mutate the shared list/dict a `Val`
  points to via its internal `shared_ptr`, never the `Val` wrapper itself)
  - changed to `Val const&`, a strictly more permissive, zero-cost
  signature. This was blocking real-world 2D-list code (`grid[i][j] = x`)
  entirely.

### 11.3 🟡 Common features and remaining semantic narrowings

- ~~**List/dict/set comprehensions**~~ — **FIXED**: `[x*2 for x in lst]`,
  `{k: v for k, v in pairs}`, `{x for x in lst if cond}`, and generator
  expressions (`sum(x for x in lst)`) all work, including multiple `for`
  clauses, multiple chained `if` filters, nested-unpack `for` targets, and
  arbitrary nesting. Eager-comprehension targets now live in a per-
  comprehension implicit scope and do not leak into the containing
  function/module or a neighboring comprehension. The first iterable still
  runs in the enclosing scope; walruses in the body bind to the nearest real
  function/module scope. `range(...)` clauses in list/dict/set comprehensions
  and later generator-expression clauses use a specialized BigInt-counter
  loop. Generator expressions use their own implicit scope and remain lazy,
  one-shot iterators. See `examples/comprehensions.py` and
  `examples/comprehension_scope_isolation.py`.
- ~~**`enumerate()`**~~ — **FIXED**, see section 8.10.
- ~~**`zip()`**~~ — **FIXED**, see section 8.10.
- ~~**`lambda`**~~ — **FIXED**, and so is general first-class-function
  support (storing/passing/returning any function value, not just a
  lambda - see section 8.5 for the full writeup). `f = lambda
  x: x + 1`, multi-param, defaults, `*args`/`**kwargs`, closures (including
  a lambda capturing and calling *itself* through its own enclosing
  variable, matching CPython's late-binding semantics), nested lambdas,
  and `key=lambda ...` for `sorted()`/`.sort()`/`min()`/`max()` (plus a
  plain builtin name like `key=len`/`key=abs` as the key function) all
  work. See `examples/lambda.py`. The `lambda i=i: ...`/`def f(i=i): ...`
  loop-variable-freezing idiom (parameter defaults are now evaluated
  exactly once, at the moment each closure instance is created, and frozen
  into it via an explicit capture — see section 11.1's fix entry above)
  now works correctly as a plain statement inside a `for`/`while` loop's
  body, **both at true module top level and nested inside a function** —
  see `examples/loop_capture.py`. ~~One narrower, disclosed gap remained:
  a `lambda` written as the element/value expression (or a filter
  condition) directly inside a comprehension/generator expression was
  hoisted to a single shared closure instance created once before the
  comprehension's loop ran~~ — **FIXED**: now recreated fresh on every
  relevant pass through the comprehension, defaults and all, via new
  `CompClause`/`Expr` hoisted-statement slots (`iterHoisted`/`condHoisted`/
  `elementHoisted`/`dictValueHoisted`) re-emitted at the exact per-
  iteration point, plus matching updates to every scope-building pass that
  needed to discover them there instead of as an ordinary statement
  sibling. See `examples/comprehension_lambda_freshness.py` and section
  10's changelog entry for the full writeup.
- ~~**`global` statement**~~ — **FIXED**: `global name` lets a function
  rebind a module-level variable directly (not just mutate it through a
  container reference, which already worked). See
  `examples/global_nonlocal.py`.
- ~~**`nonlocal` statement**~~ — **FIXED**: `nonlocal name` lets a nested
  function rebind an enclosing function's variable directly, including
  through multiple levels of nesting, sharing the real captured storage
  (not a fresh local shadow). Proven float/bool storage may stay native;
  Python ints remain boxed for BigInt promotion. See
  `examples/global_nonlocal.py`.
- ~~**Bitwise operators**~~ — **FIXED**: `&`, `|`, `^`, `~`, `<<`, `>>` and
  their augmented forms (`&=`, `|=`, `^=`, `<<=`, `>>=`) all work with
  exact CPython semantics (including the `bool`-preserving quirk,
  `TypeError` for a `float` operand, `ValueError` for a negative shift
  count). Python `int` values use boxed Val operations with small-int cases
  and BigInt promotion; boolean-only operations may use native `bool`. Hex
  (`0xFF`)/octal (`0o17`)/binary (`0b1010`) integer literals (with `_`
  separators) were added alongside this since they're the idiomatic way
  bitmasks are written. See `examples/bitwise_ops.py`.
- ~~**Triple-quoted strings**~~ — **FIXED**: `"""..."""` / `'''...'''`
  (including `f"""..."""`) now span multiple lines correctly, and a bare
  string-literal statement (the common docstring position) parses as a
  harmless discarded expression statement, matching CPython's runtime
  no-op behavior (no `__doc__` attribute access yet - that's a separate,
  larger feature needing attribute access on function/module objects).
  See `examples/triple_quoted_strings.py`.
- ~~**String prefixes**~~ — raw strings (`r"..."`, `rf"..."`/`fr"..."`)
  **FIXED**, fully supported. ~~Byte strings (`b"..."`, `rb"..."`/`br"..."`)~~
  — **FIXED**: `bytes` is now a real, distinct runtime type (and
  `bytearray` its mutable counterpart), with its own `repr()`/iteration
  (iterates to `int`s)/hashing/comparison semantics matching CPython
  exactly, not a disguised `str`. See section 8.15 and
  `examples/bytes_test.py`.
- ~~**`frozenset`**~~ — **FIXED**: immutable, hashable counterpart to
  `set`, usable as a dict key or nested inside another set, exposing all
  of `set`'s read-only methods (`.union`/`.intersection`/`.difference`/
  `.symmetric_difference`/`.issubset`/`.issuperset`/`.isdisjoint`/`.copy`)
  while correctly raising `AttributeError` on any mutating method. See
  section 8.15 and `examples/frozenset_test.py`.
- ~~**`complex` numbers**~~ — **FIXED**: a genuine third numeric type
  (`3+4j` literals, the `complex(...)` constructor including string
  parsing, `.real`/`.imag`/`.conjugate()`, `abs()`, arithmetic, `**` with
  CPython-exact floating-point rounding on every exponent form, correct
  `ZeroDivisionError` wording, hashing, and mixed int/float/complex
  arithmetic promotion), cross-checked against CPython 3.13's own
  `_Py_c_pow`/`_Py_c_quot` C source for exact last-digit FP agreement. See
  section 8.15 and `examples/complex_test.py`.
- **Starred/multiple assignment forms**:
  - ~~Chained assignment `a = b = c = 5`~~ — **FIXED**, works for any mix
    of simple/subscript/slice targets, **and** (see below) a tuple/star
    -unpack pattern on any segment, including non-final ones. See
    `examples/assert_del_chained_rawstr.py`.
  - ~~Starred unpacking target `a, *b, c = [1, 2, 3, 4]`~~ — **FIXED**:
    leading (`*b, c = ...`), middle (`a, *b, c = ...`), and trailing
    (`a, *b = ...`) star positions all work; the starred name correctly
    binds an empty list when there's nothing left to absorb (`m, *n =
    [1]` → `n == []`); nesting a star inside a sub-pattern works (`a, (b,
    *c), d = [1, (2, 3, 4), 5]`); `for`-loop targets support a star too
    (`for first, *rest in rows:`); at most one star per items list is
    enforced at parse time with CPython's exact diagnostic ("multiple
    starred expressions in assignment"); too-few-even-with-a-star raises
    `ValueError: not enough values to unpack (expected at least K, got
    N)` matching CPython. All verified byte-for-byte against `python3`.
  - ~~**Known remaining gap:** combining a starred/tuple-unpack target with
    *chained* assignment (`a, *b = c, d = [...]`, or even the non-star
    `a, b = c, d = [...]`) is still a hard parse error~~ — **FIXED**: a
    tuple/list-unpack (star or no star) target can now appear on *any*
    link of a chained assignment, not just the final one — e.g.
    `a, b = c, d = [1, 2]`, `e, *f = g, h = (10, 20)`, `x = y, z = (100,
    200)`, and nested forms like `m, (n, o) = p, q = (1, (2, 3))` all
    work, with correct `nonlocal`/closure visibility for every name
    bound this way. Root cause was two-fold: (1) the parser's
    nested/starred-target path (`tryParseNestedTargetList`'s caller)
    never looped for further `= ...` segments the way the plain
    bare-name-tuple path already did, so a star in the *primary* target
    made the whole statement a hard parse error; (2) once parsed, half a
    dozen of the codegen's scope-building passes (`collectLocalsOne`'s
    `scope->locals` insertion, free-variable/`nonlocal` capture
    detection, fast-path kind inference, top-level name collection for
    imports, `cloneStmt`'s `ChainedTarget` clone, and the "is this name
    bound anywhere" check) only ever walked a chained target's plain
    `ct.name` field, silently ignoring `ct.isNestedUnpack`/
    `ct.nestedUnpack` entirely — so even once the parser accepted the
    syntax, every name bound by a non-final tuple-unpack link was never
    registered as a real local, surfacing as a spurious "name 'x' is not
    defined" codegen error. All eight call sites were audited and fixed
    to recurse into `ct.nestedUnpack` via the existing
    `walkAssignTargetNames` helper (the same one `s.nestedTargets`
    already used for the *primary* target). Verified byte-for-byte
    against CPython for 5 distinct shapes plus a `nonlocal`-closure
    variant; full regression suite re-run clean (83/83, zero
    regressions) after the fix. See
    `examples/chained_unpack_assignment.py` and
    `examples/starred_unpack.py`.
  - ~~Starred expression in a literal/return (`return 1, *rest`,
    `[*a, *b]`, `(*a, *b)`, `{*a, *b}`, `{**a, **b}`) — hard parse
    error~~ — **FIXED**, see `examples/starred_dict_unpack.py` (this
    bullet was left stale after a later session implemented it).
- ~~**Common missing builtins**~~ — **FIXED**: `enumerate`, `zip`,
  `any`, `all`, `reversed`, `hash`, `bin`, `hex`, `oct`, `chr`, `ord`,
  `repr`, `pow`, `divmod`, `round`, `map`, `filter`, `isinstance`, `type`,
  `id`, `iter`, `next`, and `callable` are implemented. Iterator producers
  (`enumerate`, `zip`, `reversed`, `map`, `filter`) return lazy iterators;
  `iter`/`next` implement the custom iterator protocol and legacy
  `__getitem__` sequence fallback. See sections 8.10-8.11,
  `examples/builtins_batch.py`, `examples/map_filter.py`, and
  `examples/live_iterator_semantics.py`. (`abs`, `min`, `max`, `sum`,
  `len`, `list`, `tuple`, `set`, `dict`, `str`, `int`, `float`, `bool`,
  `print`, `input`, `range`, and `sorted` were supported earlier.)
- ~~**Stdlib module shims still missing**: `pathlib.Path`, and a runtime
  `typing` module (`Protocol`/`TypedDict`/`get_type_hints`, beyond the
  purely parse-time-erased type hints already supported throughout - see
  section 8).~~ — **FIXED**, see section 10's `pathlib`/`typing`
  changelog entry (`pathlib.Path` is a full pure-Python shim over real
  OS-backed filesystem primitives; `typing` erases every generic alias to
  a shared placeholder object exactly like annotations already are
  everywhere else, while `NamedTuple`/`TypedDict`/`TypeVar`/`Generic`/
  `Protocol`/`overload`/`cast`/`NewType` get real, disclosed-narrowing
  behavior - `Protocol` is nominal not structural, `get_type_hints`
  honestly raises rather than silently returning `{}`). ~~`re`, `json`~~
  — **FIXED**, see section 10's `re`/`json`
  changelog entries (both pure-Python shims with disclosed narrowings:
  `re` has no lookbehind/`VERBOSE`/mid-pattern inline flags; `json` has no
  `object_hook`/`cls`/`default` customization hooks). `math`, `itertools`,
  `functools`, `contextlib`, `enum`, `abc`, `sys`, `dataclasses`, `asyncio`
  (lazy-generator-backed, not OS-backed), and `collections` (`deque`,
  `defaultdict`, `Counter`, `OrderedDict`, `namedtuple`) are all already
  implemented - see this section's changelog entries above for each.
- **Synchronous generator expressions — now lazy with an implicit target
  scope.** The old eager-container lowering has been replaced by a
  coroutine-backed one-shot iterator: the outer iterable and its iterator
  are acquired immediately, while later clauses, filters, results, and
  starred PEP 798 expansion run on demand. Local closures share cells across
  suspension and escaped generator lifetimes; walrus/global/nonlocal binding
  and the PEP 572 iteration-target/iterable restrictions are covered too.
  Async generator expressions remain explicitly unsupported. Differential
  regressions: `examples/generator_expression_laziness.py`, with syntax
  boundary checks in `tests/run_python315_syntax_tests.sh`.

### 11.4 🟢 Common lower-urgency features (fixed issue history)

- ~~**`assert` statement**~~ — **FIXED**: `assert cond` / `assert cond,
  "message"` raises `AssertionError` exactly like CPython (message
  `str()`'d, matching CPython).
- ~~**`del` statement**~~ — **FIXED**, item/slice deletion (`del lst[i]`,
  `del lst[a:b]`, `del d[key]`, exact `IndexError`/`KeyError` messages)
  AND plain-name unbinding. For tracked ordinary function locals, `del x`
  clears `__ub_x`, so a later read or second delete raises
  `UnboundLocalError`; for tracked module globals (including a name routed
  through `global x`), it clears the module binding flag and later reads
  raise `NameError`. Re-assignment rebinds the name. Parameters,
  `nonlocal` names, function-local nested-`def` names, and direct top-level
  free-function names remain unsupported for plain-name deletion and receive
  a compile-time diagnostic. See `examples/del_name.py` and
  `examples/module_global_binding.py`.
- ~~**`for`/`while` ... `else`** clauses~~ — **FIXED**: runs only if the
  loop completes without `break`, with zero overhead for loops that don't
  use it (the tracking flag is only generated when an `else:` is present).
- ~~**`lambda` and first-class functions**~~ — **FIXED**, both together,
  since real-world `lambda` use is overwhelmingly *as* a first-class
  value (`key=`, `map`/`filter`, a callback argument). Implementation:
  every `lambda params: body` is hoisted (before any scope/type analysis)
  into a synthetic nested `def __lambda_N(params): return body` inserted
  as a real sibling statement, and the `Lambda` expression node itself is
  replaced with a plain `Name` reference to it - so a lambda gets defaults,
  `*args`/`**kwargs`, closures, and recursion (through its own enclosing
  variable, late-binding, exactly like CPython) completely for free from
  the existing nested-function machinery, with no new calling-convention
  code of its own. A bare reference to *any* function's name in value
  position (`f = some_def`, `funcs = [a, b]`, `apply(some_def)`) now
  produces a real callable `pyrt::Val` instead of the old hard compile
  error, and calling through a dynamic value - a variable, a list/dict
  element via subscript, a parenthesized/returned expression - dispatches
  through a new `pyrt::callVal` runtime helper (raising CPython's own
  `TypeError: '...' object is not callable` if it turns out not to be
  one), including call-site `*args`/`**kwargs` spreading through a dynamic
  callee. None of this touches - or slows down - the existing maximally
  fast direct-call path for a statically-known top-level/nested `def`;
  it's purely an additional, separate dispatch path for the "callee is a
  runtime value" case. `key=` on `sorted()`/`.sort()`/`min()`/`max()` is
  wired up (decorate-sort-undecorate, so the key function runs exactly
  once per element, not once per comparison), including a plain builtin
  name as the key function for the common single-argument builtins
  (`len`, `abs`, `str`, `int`, `float`, `bool`, `round`, `ord`, `chr`,
  `repr`, `bin`, `hex`, `oct`, `hash`) - a builtin with optional/multiple
  arguments or special call-site parsing (`range`, `sorted` itself, `zip`,
  etc.) can still only be *called*, not referenced as a bare value, which
  raises a clear diagnostic rather than guessing an arity. `map()`/
  `filter()` (including `filter(None, ...)`) are also now implemented,
  unblocked by this. See `examples/lambda.py`, `examples/map_filter.py`,
  and section 8.5; verified byte-for-byte against `python3`
  along with the full regression suite. The top-level-function fast path
  was not changed; no current benchmark claim is made here (see section 4).
- ~~**`@` decorator syntax**~~ — **FIXED**: `@dec`/`@dec(args)`, including
  stacking, decorator factories, and recursive/global-mutating decorated
  functions. See section 8.4. (`@staticmethod`/`@classmethod`/`@property`
  specifically have no meaning without a `class` statement.)
- ~~**`@` matrix-multiplication operator** (`a @ b`, Python 3.5+, mainly
  used with NumPy-style objects) — still a lexer error~~ — **FIXED** (this
  bullet was left stale after a later session implemented it as part of
  the full operator-overloading dunder protocol push): `@` and `@=` are
  fully supported for any class defining `__matmul__`/`__imatmul__` (new
  lexer `AtEq` token, `parseTerm` precedence, `opMatMul` dunder dispatch -
  see section 8.2 and the changelog entry in section 10). Verified
  directly: `a @ b` and `c @= b` on a custom `Vec.__matmul__` class match
  CPython exactly. This engine still has no NumPy/array support in scope
  (there's nothing built-in for `@` to do on plain numbers - CPython
  itself raises `TypeError: unsupported operand type(s)` for `5 @ 3`
  too), so the only thing this operator is actually useful for here is
  exactly the dunder-dispatch case, which already works.
- ~~**Positional-only / keyword-only parameter markers**~~ — **FIXED**:
  `def f(a, b, /, c, *, d):` (bare `/` and bare `*` separators) parses and
  enforces call-site rules correctly - `f(1, 2, 3, d=4)` works, and passing
  a positional-only parameter by keyword (or a keyword-only one
  positionally) is rejected like CPython. Plain `*args`/`**kwargs` already
  worked before this.
- ~~**Complex numbers** (`3+4j`)~~ — **FIXED**: the `j`/`J` numeric-literal
  suffix is recognized, and a full `K::Complex` value kind backs real
  arithmetic (`+`/`-`/`*`/`/`/`**`), `.real`/`.imag`, `abs()`, and
  CPython-matching `repr()`/`str()` formatting (including the
  `(3+4j)`-style parenthesized form). See `examples/complex_test.py`,
  verified byte-for-byte against CPython.
- ~~**`match` / `case` structural pattern matching**~~ (Python 3.10+) —
  **FIXED**, see section 8.14 and `examples/match_stmt.py`.

### 11.5 ⚪ Large, deliberately out-of-scope language areas

These are already disclosed in section 9's limitations list (item 8) as
intentionally not promised — repeated here only so this section is a
complete picture of "everything not yet CPython-exact," not because they're
newly-discovered:

- ~~`class` / OOP~~ (inheritance, `__init__`, `self`, `super()`, instance
  attributes) — **FIXED**, see section 8.11's detailed writeup (moved out
  of this out-of-scope list since it's no longer out of scope). ~~What's
  still genuinely out of scope within `class`: multiple inheritance,
  metaclasses, `@classmethod`/`@staticmethod`/`@property`, dataclasses,
  `__slots__`~~ — all of these are now implemented too (this bullet is a
  stale historical note from an earlier point in the project): real C3-
  linearized multiple inheritance (`super()` resolves cooperatively along
  the actual instance's full MRO, not just a single static base chain -
  see `examples/multiple_inheritance.py`); `@classmethod`/`@staticmethod`
  (see `examples/static_class_methods.py`); `@property` (getters AND
  setters, plus the full general descriptor protocol - see
  `examples/descriptors.py`); `@dataclass` (see section 10's dataclass
  entry and `DOCUMENTATION.md`'s own dataclass narrowings just below);
  `__slots__` is now a real, enforced storage restriction (see
  section 11's changelog and `examples/slots_class.py`) - assigning an
  attribute NOT listed anywhere in the full MRO's `__slots__` union IS
  now rejected with CPython's exact `AttributeError` wording, and a
  fully slotted hierarchy genuinely has no instance `__dict__`
  (`hasattr(obj, '__dict__')` is `False`, matching real CPython); a
  subclass that doesn't declare its own `__slots__` correctly regains a
  real, live-aliased `__dict__` for the whole instance (matching
  CPython's actual MRO-wide rule, not a per-class one).
  `class Foo(list): pass`-style built-in-base-class subclassing is still
  rejected (a true remaining gap, not yet fixed). Operator-overload
  dunders beyond `__init__`/`__str__`/`__repr__` ARE now also supported
  (`__eq__`/`__hash__`/`__add__`/`__getitem__`/... - see the "Full
  operator-overloading dunder protocol" changelog entry in section 10)
  — this bullet's own earlier claim that they weren't is likewise stale.
  `__new__` is also now supported (see section 10's `__new__`/`cls()`-
  callable/`object` changelog entry) with the disclosed narrowing that
  `metaclass=` has no real invocation hook (declared, parsed, silently
  has no effect on instance construction).
- ~~`try` / `except` / `raise` / `finally`~~ — **FIXED**, see section 8.3
  (moved out of this out-of-scope list since it's no longer out of
  scope). Still out of scope within exception handling: custom exception
  *types* raised/caught by real class identity/inheritance (`class
  MyError(Exception): ...` used with `raise`/`except` still goes through
  a separate bare-name tag mechanism, not real class dispatch - see
  section 8.3's narrowing and section 8.11's last narrowing bullet).
  ~~exception groups (`except*`)~~ are now supported too (with the
  disclosed partial-group-splitting narrowing - see section 8.3).
- ~~Generators (`yield`, `yield from`) and generator-based iterators.~~ —
  **FIXED**, including true laziness/infinite generators - see section
  10's "true lazy coroutines" entry.
- ~~`async def` / `await` / asyncio.~~ — **FIXED** with REAL concurrency
  (native C++20 coroutine suspension/resumption through an actual event
  loop, verified via genuine overlapped `asyncio.gather`/`sleep`
  execution - not a synchronous-equivalent simulation) - see section
  8.16 for the full writeup and its disclosed narrowings.
- **Basic flat-file imports for supported modules are implemented; full
  CPython import support is not.** Section 8.12 describes the compile-time
  resolver and inlining path for flat `.py` modules the transpiler can
  itself compile. This does **not** mean arbitrary standard-library modules
  work: the same section says most real CPython stdlib modules still fail
  to compile, and native extension modules such as `_ctypes` need a native
  implementation rather than `.py` inlining. Dotted/package/relative imports
  and automatic per-module namespaces remain unsupported. Imports inside
  functions and ordinary control-flow suites are supported; imports inside
  class bodies are still rejected. PEP 810 lazy-import syntax is parsed but
  lowered eagerly, not with CPython's deferred-import semantics. See
  section 8.12 for the exact boundary.
- ~~Functions as first-class values~~ (`g = f`, passing a function by
  name, storing functions in a list/dict, returning a function from
  another function) — **FIXED**, see section 8.5's detailed writeup
  (moved out of this out-of-scope list since it's no longer out of scope).
- ~~Compile-time `UnboundLocalError` detection~~ — **FIXED**, see item 4 in
  section 9's limitations list for the full writeup (moved out of this
  out-of-scope list since it's no longer out of scope).

---

## 12. Suggested next order of attack

This is a historical priority roadmap, not an exhaustive checklist for full
CPython compatibility. A completed roadmap item means that specific
milestone was implemented; it does not mean the entire language or standard
library is complete. For the current boundaries, see sections 9, 11.3, and
11.5.

1. ~~Fix the f-string `=` debug-specifier silent-wrong-output bug~~ — **DONE.**
2. ~~`global`/`nonlocal` statements~~ — **DONE** (both; native float/bool
   storage may remain unboxed across closures, while Python ints stay boxed).
3. ~~Bitwise operators (`& | ^ ~ << >>` + augmented forms)~~ — **DONE**
   (pulled forward from its original 🟡-tier spot since it was a
   self-contained, well-scoped win; hex/octal/binary integer literals were
   added alongside it as a natural prerequisite for writing bitmasks).
4. ~~List/dict/set comprehensions~~ — **DONE** (including generator
   expressions and the specialized BigInt-counter `range()` loop).
5. ~~`enumerate()`, `zip()`, `any`/`all`, and the rest of the common
   builtins batch~~ — **DONE** (`round`, `divmod`, `pow`, `chr`, `ord`,
   `repr`, `bin`, `hex`, `oct`, `hash`, `reversed` were pulled forward and
   closed in the same pass too, since each was small and self-contained).
   `isinstance`/`type`/`id` and `iter`/`next` were completed in later
   passes; see sections 8.10-8.11 for type introspection and iterator
   protocols.
6. ~~Triple-quoted strings (docstrings/multi-line text)~~ — **DONE**.
6a. ~~`assert`/`del`, chained assignment, `for`/`while...else`, raw
   strings, and byte strings~~ — **DONE**. Byte strings are a real distinct
   `bytes` type (with mutable `bytearray` support), not an explicit
   non-goal; see section 8.15 and `examples/bytes_test.py`. Also fixed in
   this pass: a pre-existing compile bug in nested subscript assignment
   (`grid[0][0] = 9` didn't compile) - see section 11.2.
6b. ~~Starred-unpack targets (`a, *b, c = [...]`)~~ — **DONE**, all
   positions (leading/middle/trailing), empty-star capture, nested
   patterns, and `for`-loop star targets. Direct testing also surfaced a
   pre-existing silent-wrong-answer bug (`a, b = [1, 2, 3]` silently
   dropped the third element instead of raising `ValueError`); both were
   fixed together via `pyrt::unpackExact`/`pyrt::unpackStar`, used uniformly
   by plain assignment, chained assignment, nested patterns, `for`-loop
   targets, and comprehension `for`-clause targets. Chained assignment can
   combine with a tuple-unpack target on any link, including non-final
   segments and a parenthesized leading target. See
   `examples/starred_unpack.py`, `examples/chained_unpack_assignment.py`,
   and section 11.1 for the regression history.
7. ~~`lambda` and first-class functions (`map`/`filter`, `key=`
   callbacks)~~ — **DONE**, all together (see section 8.5 for the
   detailed writeup) - lambdas are implemented by hoisting them into
   synthetic nested `def`s, which also unlocked general first-class
   function values (storing/passing/returning any function, calling
   through a dynamic value via the new `pyrt::callVal`), `map`/`filter`,
   and `key=` on `sorted`/`.sort`/`min`/`max` (including a builtin name as
   the key function) all at once, since they share the same underlying
   "a function is now a real callable value" mechanism.
8. ~~Correctness bugs found via adversarial function/lambda testing~~ —
   **DONE**: the `for ... in range(...)` post-loop-variable-value bug, the
   `def`/`lambda` self-named-default and closure-default-freezing issues,
   the later top-level definition-time-default gap (section 9, item 3), and
   the `def`-nested-inside-a-block compile crash — see sections 9, 11.1,
   and 10 for the recorded fixes.
9. ~~Remaining builtins (`isinstance`, `type`, `id`)~~ — **DONE**, see
   section 8.10 (`isinstance`/`type` now also recognize user-defined
   classes, see section 8.11). ~~Still not done: `iter`, `next`,
   `callable`~~ — **DONE** too (this item was left stale after a later
   session implemented them), see section 8.10.
10. ~~The comprehension-embedded-lambda per-iteration-freshness gap
   (section 8.5/11.3)~~ — **DONE**: implemented the `Expr`/`Stmt`
   AST-ordering restructuring in `include/pytocppiler/ast.hpp` this previously
   deferred (`struct Stmt;` forward-declared ahead of `CompClause`,
   mirroring `MatchCase::body`'s existing pattern), giving `CompClause`
   its own `iterHoisted`/`condHoisted` slots and `Expr` its own
   `elementHoisted`/`dictValueHoisted` slots for comprehension-internal
   hoisted lambda-defs, re-emitted by `emitComprehension` at the exact
   per-iteration point instead of once before the comprehension's loop
   even starts. Needed matching updates to `collectLocalsOne`,
   `collectFreeRefs`, and the `inferAll` native-type-inference sweep (via
   a new shared `forEachComprehensionHoisted` helper) since these hoisted
   defs live inside an expression's own slot, invisible to the usual
   statement-tree recursion. See `examples/comprehension_lambda_freshness.py`
   (9 scenarios, byte-for-byte verified against CPython) and section 10's
   changelog entry for full detail.
11. ~~`class` / OOP (single inheritance, `__init__`, `self`, `super()`,
   instance attributes, `__str__`/`__repr__`)~~ — **DONE**, see section
   8.11 for the full writeup. ~~No multiple inheritance/classmethod/
   staticmethod/property~~ — these are now also supported (basic multiple
   inheritance with C3-style MRO via `super()`, and
   `@staticmethod`/`@classmethod`/`@property`/`@name.setter` - see
   `examples/multiple_inheritance.py` and `examples/static_class_methods.py`;
   this bullet was left stale after later sessions implemented them).
   ~~Still genuinely not supported: ... dataclasses ... and the wider
   operator-overloading surface beyond section 8.11.1's list~~ — both
   also now fixed in later sessions (`@dataclass` is supported; the
   operator-overloading dunder protocol is now the full list in section
   8.11.1, not a narrower subset) - this clause, too, was left stale.
   Still genuinely not supported: real `metaclass=` invocation; classes are
   still module-top-level only. `__slots__` enforcement is now implemented
   (real storage restriction, not just parsed - see section 11's
   changelog) - this bullet was left stale after that later fix.
12. **Basic import resolution for supported flat `.py` modules — DONE.**
   The milestone added compile-time resolution/inlining for flat modules
   the transpiler can itself compile, including searching a discovered
   Python installation's module paths. It does **not** complete CPython's
   import system or make the full standard library usable: section 8.12
   says most real stdlib modules still fail to compile, native extension
   modules need native support, and dotted/package imports and per-module
   namespaces remain unsupported. Nested function/control-flow imports
   are supported; PEP 810 lazy imports are parsed but lowered eagerly.
   See section 8.12 for the exact boundary.
13. ~~Everything else in the 🟢 tier (starred expressions in literals,
   `%`-tuple formatting, `.format()`, positional/keyword-only params,
   complex numbers, `match`/`case`)~~ — **DONE**, all of these now work
   (see sections 8.6, 8.7, 8.14, 8.15, and `examples/`). ~~Arbitrary-
   precision integers~~ — **DONE** (section 2, 11.1, `examples/bignum.py`).
   What's left of the ⚪ tier (~~generators~~ and ~~async~~ are now **DONE**
   too, see section 10/8.16; ~~`UnboundLocalError` detection~~ is now
   **DONE** too, see section 9 item 4 — this bullet was left stale after
   those later fixes) is: unifying custom exception *types* with the new
   real `class` system, dotted/package imports, and the remaining
   `class`/`import` narrowings themselves, toward the selected latest-stable
   CPython grammar target. This does not expand the project's scope into a
   claim of complete CPython runtime or standard-library compatibility.
