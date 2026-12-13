# PyToCp-Piler

<p align="center">
  <img src="docs/assets/hero.svg" alt="PyToCp-Piler — Python in. Native C++ out." width="100%">
</p>

<p align="center">
  <strong>Ahead-of-time Python-to-C++23 compiler for native applications.</strong><br>
  Broad application-level feature coverage. Inspectable C++ output. PyToCp-Piler’s own C++ runtime.
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#feature-highlights">Features</a> ·
  <a href="DOCUMENTATION.md">Language reference</a> ·
  <a href="docs/index.html">GitHub Pages source</a> ·
  <a href="CONTRIBUTING.md">Contribute</a>
</p>

---

## Python in. Native C++ out.

PyToCp-Piler translates supported `.py` programs into **inspectable C++23 source** and can compile that source into native executables. Generated programs use PyToCp-Piler’s own C++ runtime—not an embedded CPython interpreter. Keep working in Python, inspect or archive the emitted C++, and build with GCC, Clang, or MSVC.

The project is designed for developers who value the **native artifact and deployment model** as much as the source language. Its broad, documented feature profile reaches well beyond expressions and numeric loops, while still being explicit about the Python features and runtime behaviors it does not implement.

## Why PyToCp-Piler?

| What you get | Why it matters |
|---|---|
| **A real C++ artifact** | Emit `.cpp` you can inspect, archive, compile with your C++ toolchain, or integrate into a native build. `--standalone` embeds the runtime in one generated source file. |
| **Python-style dynamic values** | Stay in a Python-like programming model within the documented profile—without manually rewriting the program in C++. |
| **Arbitrary-precision integers** | Python `int` values stay boxed as `pyrt::Val`; checked fast helpers preserve BigInt promotion instead of silently narrowing to fixed-width integers. |
| **Selective specialization** | Eligible direct calls can use specialized overloads; proven `float`/`bool` paths can use native C++ types. GCC PGO is available for workload-specific builds. |
| **Broad language coverage** | Functions, closures, classes, exceptions, context managers, comprehensions, generators, pattern matching, core async/await, and a growing set of standard-library shims. |
| **A visible compatibility boundary** | The detailed reference and CPython differential fixtures make supported behavior and known gaps easier to evaluate. |

> **In one sentence:** Choose PyToCp-Piler when you want to turn a broad profile of Python application code into C++23 you can inspect and ship with a native runtime—without claiming every Python program is supported.

## Quick start

### Requirements

- A C++23-capable GCC or Clang on Linux/macOS, or GCC, Clang, or MSVC on Windows.
- CPython is used as the reference interpreter for differential tests; it is not embedded in the generated application.

### Linux / macOS

```sh
make native
./build/pytocppiler --help

# Translate, compile, and run
./build/pytocppiler run examples/basics.py

# Build a native program without running it
./build/pytocppiler build examples/basics.py

# Emit C++ source only
./build/pytocppiler transpile examples/basics.py -o /tmp/basics.cpp
```

To make one self-contained generated source file, use `--standalone`:

```sh
./build/pytocppiler transpile examples/basics.py --standalone -o /tmp/basics.cpp
g++ -std=c++23 /tmp/basics.cpp -o /tmp/basics
/tmp/basics
```

`make` selects GCC first, then Clang. Set `CXX=/path/to/compiler` to choose a compiler explicitly. Use `./build/pytocppiler check file.py` to validate without writing generated files.

### Windows

```bat
build.bat
build\pytocppiler.exe run examples\basics.py
```

To cross-compile a Windows x64 executable from Linux/macOS, install a Windows-targeting MinGW-w64 toolchain and run:

```sh
./build/pytocppiler build --windows examples/basics.py
```

See [`DOCUMENTATION.md`](./DOCUMENTATION.md) for compiler discovery, target requirements, all CLI options, and Wine-based Windows testing.

## Feature highlights

The profile is **broad and application-oriented**, not limited to small scripts or numeric kernels. The table gives representative examples; it is not a substitute for the detailed compatibility notes.

| Area | Representative implemented features |
|---|---|
| **Functions** | Recursion, closures, `nonlocal`, defaults, `*args`/`**kwargs`, lambdas, first-class function values |
| **Object-oriented code** | C3 multiple inheritance, `super()`, descriptors, dataclasses, operator-overloading dunders, enforced `__slots__` |
| **Control flow & syntax** | `if`, loops, `with`, `match`/`case`, unpacking, walrus operator, f-strings |
| **Containers & iteration** | Lists, tuples, dictionaries, sets, comprehensions, lazy generators, custom iteration |
| **Errors & async** | `try`/`except`/`else`/`finally`, context-manager exception handling, core `async`/`await` concurrency |
| **Runtime & shims** | Boxed arbitrary-precision integers; `math`, `json`, `re`, `collections`, `itertools`, `functools`, `asyncio`, and more, with documented API boundaries |

For exact syntax, semantic differences, and standard-library shim details, go to the [implemented feature reference](./DOCUMENTATION.md#8-implemented-feature-reference) and [scope and limitations](./DOCUMENTATION.md#9-scope--honest-limitations).

## Measured performance

A five-run sample on the included recursive-Fibonacci-plus-prime-count benchmark (GCC 14.2.0, CPython 3.15.2) produced byte-identical stdout and stderr for all builds:

| Build | Median wall time (range) | Relative to CPython |
|---|---:|---:|
| CPython 3.15.2 | 6.896 s (6.844–6.992 s) | 1.00× |
| Generated C++ `-O3 -march=native -flto -funroll-loops` | 0.891 s (0.858–0.909 s) | 7.74× |
| Same C++ flags + workload-trained GCC PGO | 0.807 s (0.784–0.836 s) | 8.55× |

The PGO profile was trained on this benchmark. These are **workload-, machine-, and toolchain-specific results**, not a universal speed claim and not a head-to-head comparison with Nuitka, Cython, Pythran, or PyPy. See [`benchmark/README.md`](./benchmark/README.md) for reproduction commands and caveats.

## Which tool fits your project?

These tools have different strengths. PyToCp-Piler is not a universal replacement for them.

| Tool | A strong fit when… |
|---|---|
| **PyToCp-Piler** | You want inspectable C++23 output and a native application using PyToCp-Piler’s C++ runtime, and your code fits its documented feature profile. |
| [Nuitka](https://nuitka.net/user-documentation/user-manual.html) | Your priority is compiling and distributing an existing Python application and its dependencies. |
| [Cython](https://cython.readthedocs.io/en/latest/src/quickstart/overview.html) | You need Python extension modules, C/C++ interoperability, or explicitly typed performance-critical sections. |
| [Pythran](https://pythran.readthedocs.io/en/latest/MANUAL.html) | You are optimizing scientific or numerical kernels, especially NumPy-heavy code. Pythran can also emit raw C++. |
| [PyPy](https://doc.pypy.org/en/latest/architecture.html) | You want to run existing Python with a tracing JIT instead of producing C++ ahead of time. |

**The differentiator is the combination:** a broad application-level feature profile, Python-style dynamic values with arbitrary-precision integers, inspectable C++23 output, and a native runtime that does not embed CPython. If broad CPython/package compatibility or specialized numeric-kernel performance is your main goal, another tool may be the better choice.

## Compatibility and testing

PyToCp-Piler targets CPython-compatible behavior **within its documented and
evolving feature profile**. It does not promise full Python-language or
standard-library compatibility. The Python transpiler accepts `.py` files;
`.mx` and `.max` are reserved for the future Max language. Constructs
recognized as unsupported are intended to produce source diagnostics; known
semantic narrowings and runtime gaps are listed in the reference.

Latest recorded verification on **2026-11-06** used CPython 3.15.2: the full differential suite passed **99/99** examples, and the separate `sys.exit()` boundary suite passed **23/23** comparisons. These results describe the tested fixtures, not all Python programs. Run the suites with:

```sh
PYTHON=/path/to/python3.15 make test
PYTHON=/path/to/python3.15 make test-python315-grammar
```

See [`tests/README.md`](./tests/README.md) for suite descriptions and [`examples/README.md`](./examples/README.md) for a feature-oriented tour of the fixtures.

## Project layout

```text
src/
├── cli/                 command-line application
└── compiler/            lexer, parser, and code generator
include/pytocppiler/     shared compiler headers
runtime/                 C++ runtime used by generated programs
examples/                demonstrations and differential fixtures
tests/                   test runners and CPython-oracle helpers
benchmark/               performance harness and reproduction notes
docs/                    GitHub Pages landing page and visual assets
```

- **[Full technical documentation](./DOCUMENTATION.md)** — pipeline, feature reference, performance, known limitations, and remaining gaps.
- **[Examples index](./examples/README.md)** — browse demonstrations by language feature.
- **[Test guide](./tests/README.md)** — run the differential, boundary, grammar, and Windows suites.
- **[Contributing guide](./CONTRIBUTING.md)** — development setup and regression expectations.
- **[GitHub Pages source](./docs/index.html)** — project landing page. To publish it, open **Settings → Pages**, choose **Deploy from a branch**, select the default branch and `/docs` folder, and save.

## Project principles

1. **Be clear about behavior.** Document supported features and known semantic differences.
2. **Preserve Python integers.** Integer fast paths remain boxed and arbitrary-precision; do not silently narrow to fixed-width values.
3. **Keep generic calls correct.** Mismatched call shapes or kinds use generic dispatch; specialization is additive.
4. **Measure before claiming.** Performance results must name the workload, compiler, flags, and reference interpreter.

---

<p align="center"><sub>PyToCp-Piler · Python in. Native C++ out. · C++23 output · documented feature profile</sub></p>
