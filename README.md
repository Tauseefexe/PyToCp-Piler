# PyToCp-Piler

<p align="center">
  <img src="docs/assets/hero.svg" alt="PyToCp-Piler — Python in. Native C++ out." width="100%">
</p>

<p align="center">
  <strong>Ahead-of-time Python-to-C++23 compiler for native applications.</strong><br>
  Broad Python language-feature coverage—not full CPython compatibility. Inspectable C++ output. PyToCp-Piler’s own C++ runtime.
</p>

<p align="center"><strong>Preview: <a href="docs/releases/v0.13.0-preview.1.md">v0.13.0-preview.1</a> — not a stable release</strong></p>

<p align="center"><a href="https://github.com/Tauseefexe/PyToCp-Piler/actions/workflows/ci.yml"><img src="https://github.com/Tauseefexe/PyToCp-Piler/actions/workflows/ci.yml/badge.svg" alt="Linux and Windows CI status"></a></p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#terminal-demo">Terminal demo</a> ·
  <a href="#feature-highlights">Features</a> ·
  <a href="#architecture">Architecture</a> ·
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
| **Arbitrary-precision integers** | The general Python `int` representation is boxed as `pyrt::Val`; checked helpers preserve BigInt promotion. Guarded int64 specializations are emitted only for proven-safe shapes and retain the generic fallback rather than silently narrowing. |
| **Selective specialization** | Eligible direct calls can use specialized overloads; proven `float`/`bool` paths and guarded int64 bodies can avoid generic dispatch while retaining correct fallbacks. GCC PGO is available for workload-specific builds. |
| **Broad language coverage** | Functions, closures, classes, exceptions, context managers, comprehensions, generators, pattern matching, core async/await, and a growing set of standard-library shims. |
| **A visible compatibility boundary** | The detailed reference and CPython differential fixtures make supported behavior and known gaps easier to evaluate. |

> **In one sentence:** Choose PyToCp-Piler when you want to turn a broad profile of Python application code into C++23 you can inspect and ship with a native runtime—without claiming every Python program is supported.

## Quick start

### Requirements

- A C++23-capable GCC or Clang on Linux/macOS, or GCC, Clang, or MSVC on Windows.
- CPython is used as the reference interpreter for differential tests; it is not embedded in the generated application.

### Linux / macOS

```sh
make native                 # maximum local-speed build (tuned for this PC)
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

`make` selects GCC first, then Clang. Set `CXX=/path/to/compiler` to choose a compiler explicitly. `make native` builds a machine-tuned executable; it may not run on an older/different CPU. For a shareable compiler executable, run `make portable` and use `build/pytocppiler-portable`. Use `./build/pytocppiler check file.py` to validate without writing generated files.

### Windows

```bat
build.bat                              rem maximum local-speed build
build\pytocppiler.exe run examples\basics.py
build.bat --portable                  rem architecture-neutral compiler build
```

To cross-compile a Windows x64 executable from Linux/macOS, install a Windows-targeting MinGW-w64 toolchain and run:

```sh
./build/pytocppiler build --windows examples/basics.py
```

See [`DOCUMENTATION.md`](./DOCUMENTATION.md) for compiler discovery, target requirements, all CLI options, and Wine-based Windows testing.

## Terminal demo

Run the reproducible walkthrough with `./tools/terminal_demo.sh`. It checks the example, transpiles it, builds/runs it in a temporary directory, and leaves no generated files in the repository. This abbreviated transcript was captured from the current preview build with GCC 14.2; local build messages and paths vary by platform:

```text
$ ./build/pytocppiler --version
PyToCp-Piler 0.13.0-preview.1

$ ./build/pytocppiler check examples/terminal_demo.py
examples/terminal_demo.py: OK - no errors, transpiles cleanly to 90 line(s) of C++

$ ./build/pytocppiler run examples/terminal_demo.py
squares: [1, 4, 9, 16, 25]
sum of squares: 55
Program exited with code 0
```

The input is [`examples/terminal_demo.py`](./examples/terminal_demo.py); the script is [`tools/terminal_demo.sh`](./tools/terminal_demo.sh).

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

## Architecture

![PyToCp-Piler architecture: Python source through lexing, parsing, scope/type analysis, C++ code generation, runtime and native compilation, with CPython differential testing.](./docs/assets/architecture.svg)

The CLI coordinates the pipeline. The lexer and parser build the AST; compiler analysis resolves bindings, captures and supported specializations; code generation emits inspectable C++23. The generated source is compiled with `runtime/pyrt.hpp` and a C++23 toolchain. Tests compare the generated program with the pinned CPython oracle. See the [technical documentation](./DOCUMENTATION.md) for implementation details.

## Measured performance

A five-run sample on Linux x86_64 (Intel Xeon @ 2.60GHz, two visible CPUs), GCC 14.2.0, and CPython 3.15.2 produced byte-identical stdout and stderr for every build:

| Build | Median wall time (range) | Relative to CPython |
|---|---:|---:|
| CPython 3.15.2 | 9.965 s (9.806–10.026 s) | 1.00× |
| Generated C++ `-O2 -flto` | 12.550 s (12.435–12.663 s) | 0.79× |
| Generated C++ `-O3 -march=native -flto -funroll-loops` | 5.861 s (5.774–6.870 s) | 1.70× |

These are **workload-, machine-, and toolchain-specific measurements**, not a universal speed claim and not a head-to-head comparison with Nuitka, Cython, Pythran, or PyPy. The portable build was slower than CPython on this benchmark; the machine-tuned native build was faster. Reproduce with `TRIALS=5 PYTHON=/path/to/python3.15 CXX=g++ ./benchmark/run_benchmark.sh`. See [`benchmark/README.md`](./benchmark/README.md) for exact flags and caveats.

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

Latest focused verification on **2026-11-06** used pinned CPython 3.15.2: `make test-python315-grammar` passed its syntax probes, C++ helper tests, and **18 exact-output runtime fixtures**, including isolated eager-comprehension targets, closure capture, and walrus binding. The strict grammar-coverage gate remains incomplete; these tests do not imply full Python compatibility. A full-suite run for this exact snapshot has not completed. Run the suites with:

```sh
PYTHON=/path/to/python3.15 make test
PYTHON=/path/to/python3.15 make test-python315-grammar
```

See [`docs/PYTHON_3_15_2_GRAMMAR_COVERAGE.md`](./docs/PYTHON_3_15_2_GRAMMAR_COVERAGE.md) for the production/alternative inventory, [`tests/README.md`](./tests/README.md) for suite descriptions, and [`examples/README.md`](./examples/README.md) for a feature-oriented tour of the fixtures.

## Technical feedback

This preview is for evaluation. If you find a mismatch or have a focused compiler-design suggestion, open an [issue on GitHub](https://github.com/Tauseefexe/PyToCp-Piler/issues) with the smallest reproducible `.py` program, `pytocppiler --version`, host C++ compiler, and CPython version/output. Please check the documented feature boundaries first; an explicitly unsupported construct is not a miscompilation report. Avoid posting private inputs or secrets.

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
- **[GitHub update guide](./GITHUB_UPLOAD.md)** — refresh the existing repository with Git and `push_to_github.bat`.
- **[GitHub Pages source](./docs/index.html)** — project landing page. To publish it, open **Settings → Pages**, choose **Deploy from a branch**, select the default branch and `/docs` folder, and save.
- **[Preview release notes](./docs/releases/v0.13.0-preview.1.md)** — clearly labeled evaluation release; not a stable compatibility promise.
- **[Technical articles](./docs/articles/index.md)** — comprehension-scope design and correctness-preserving fast paths.
- **[Development progress](./docs/DEVELOPMENT_PROGRESS_2026-11.md)** — latest verification, limitations, and next priorities.

## License

PyToCp-Piler-authored code and documentation are licensed under the MIT License; see [`LICENSE`](./LICENSE). Bundled third-party-derived grammar and Unicode data retain their upstream terms, documented in [`THIRD_PARTY_NOTICES.md`](./THIRD_PARTY_NOTICES.md) with license texts under `LICENSES/`.

## Project principles

1. **Be clear about behavior.** Document supported features and known semantic differences.
2. **Preserve Python integers.** General integer paths remain arbitrary-precision; guarded native int64 paths must prove their range and retain a correct boxed fallback.
3. **Keep generic calls correct.** Mismatched call shapes or kinds use generic dispatch; specialization is additive.
4. **Measure before claiming.** Performance results must name the workload, compiler, flags, and reference interpreter.

---

<p align="center"><sub>PyToCp-Piler · Python in. Native C++ out. · C++23 output · documented feature profile</sub></p>
