# PyToCp-Piler

**PyToCp-Piler** is a C++23 tool that translates a tested subset of Python
source into C++23 and can compile the generated program into a native
executable. Its goal is Python-like behavior with native execution speed,
while reporting unsupported syntax rather than silently pretending that the
whole Python language is supported.

PyToCp-Piler accepts **`.py` source files only**. The `.mx` and `.max`
extensions are explicitly reserved for the future Max language and are
rejected by this Python transpiler.

> This README is the quickstart. [`DOCUMENTATION.md`](./DOCUMENTATION.md)
is the detailed reference: supported syntax and runtime behavior, build and
compiler-selection details, limitations, regression methodology, and the
remaining compatibility gaps.

## Highlights

- Python-style arbitrary-precision integers in the runtime, with native
  fixed-width fast paths where whole-program analysis proves them safe.
- Python-like functions, closures, classes, containers, exceptions,
  generators, comprehensions, f-strings, and a range of standard-library
  shims. The exact supported subset and its limits are documented.
- Lazy generators and an asynchronous runtime implemented with C++20
  coroutines and a native event loop; see the async section in the reference
  for the verified behavior and disclosed narrowings.
- GCC-first, then Clang compiler discovery; MSVC is also supported on
  Windows. `CXX` can select a compiler explicitly. If no suitable compiler
  is found, the CLI prompts for a path when run interactively.
- Windows x64 target builds are supported. On Linux/macOS, install a
  Windows-targeting MinGW-w64 GCC or Clang toolchain; on Windows, the
  selected host compiler can produce the `.exe`.

This project does **not** claim full CPython compatibility. The latest
native differential run passed **86/86 root-level fixtures** against
CPython 3.13.18, comparing stdout, stderr, and exit status. The reference
maintains the supported subset and known gaps. Clang, MSVC, and Windows
cross-compilation were not available for verification in that run.

## Build and run

### Linux / macOS

```sh
make native
./build/pytocppiler --help
./build/pytocppiler run examples/basics.py
make test                         # CPython differential regression suite
```

`make` selects GCC first and Clang second. Set `CXX=/path/to/compiler` to
override that choice. A C++23-capable toolchain is required to build the
transpiler.

To target Windows from Linux/macOS, install a Windows-targeting
MinGW-w64 compiler (for example, `x86_64-w64-mingw32-g++`) and use:

```sh
./build/pytocppiler build --windows examples/basics.py
```

Install Wine as well if you want `run --windows` to execute the resulting
`.exe` from the host. The Windows differential suite is
`tests/run_tests_windows.sh`; it requires MinGW-w64 and Wine and will clearly
skip when either is missing.

### Windows

```bat
build.bat
build\pytocppiler.exe --help
build\pytocppiler.exe run examples\basics.py
```

`build.bat` tries GCC, Clang, and then MSVC, honoring an explicit `CXX`
first. MSVC should be invoked from a Visual Studio Developer Command
Prompt. `quickbuild.bat` is an optional faster-to-build, slower-to-run
compiler-development build.

## Usage

```text
pytocppiler check <file.py>                 validate without writing files
pytocppiler transpile <file.py> [-o out.cpp] emit C++ source only
pytocppiler build <file.py>                 translate and compile, do not run
pytocppiler run <file.py>                   translate, compile, and run
pytocppiler inspect <file.py>               summarize the parsed source
pytocppiler <file.py>                       shorthand for run
```

Useful flags include `-I dir` for module search paths, `--verbose` for
compiler and pipeline diagnostics, `--debug`, `--release`, `--standalone`,
`--windows`, `--version`, and `--help`. The generated program is compiled
with the selected C++ compiler. PyToCp-Piler honors `CXX`; otherwise it
searches GCC, Clang, then MSVC on Windows. If none is found, it asks for a
compiler path when attached to an interactive terminal. A Windows target
from Linux/macOS requires a cross-compiler; see the detailed build guide in
`DOCUMENTATION.md`.

## Repository map

- `src/`, `include/` — the compiler front end, code generator, diagnostics,
  and command-line application.
- `runtime/pyrt.hpp` — the C++ runtime used by generated programs.
- `examples/` — Python regression fixtures and demonstrations.
- `tests/run_tests.sh` — compares native generated-program output and exit
  status with CPython.
- `tests/run_tests_windows.sh` — Windows x64 cross-compile and Wine test,
  when the required tools are installed.
- `benchmark/` — performance-comparison harness; results are
  machine/toolchain-specific.
- `Makefile`, `build.bat` — normal compiler builds; `make quick` and
  `quickbuild.bat` are intended only for rapid compiler-development cycles.
- [`DOCUMENTATION.md`](./DOCUMENTATION.md) — detailed language reference,
  pipeline design, measured performance, known limitations, and gap tracker.

## Project rule

The project aims to reject unsupported constructs with clear diagnostics
rather than silently miscompile them. Compatibility claims are limited to
the documented subset and the tests that have actually been run; consult
`DOCUMENTATION.md` for known limitations and the current regression status.
