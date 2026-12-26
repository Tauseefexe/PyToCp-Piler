# Technical demo submission draft

**Status: not posted.** Choose a community, review its current rules, and add the confirmed public repository URL before submitting.

## Suggested title

> I built a Python-to-C++23 compiler with an inspectable native output—here is the terminal demo and the scope/BigInt trade-offs

## Short post

PyToCp-Piler is an ahead-of-time compiler for a documented profile of Python. It emits C++23 you can inspect, and the generated program uses the project's C++ runtime rather than embedding CPython. This is an early preview, not a drop-in Python implementation.

A quick local demo:

```sh
make native
./tools/terminal_demo.sh
```

The sample program builds a list with a comprehension and prints its values and sum. The compiler can also emit a standalone `.cpp` file for a C++23 toolchain.

The interesting engineering work is less “translate syntax into C++” and more preserving language semantics: comprehension scopes and closure cells, Python's arbitrary-precision integers, evaluation order, and generic fallbacks around guarded specialization. The project includes CPython 3.15.2 differential tests and documents known unsupported cases, including async generator expressions.

The checked-in benchmark is reproducible with `benchmark/run_benchmark.sh`. On one two-vCPU Linux sandbox, the native profile beat CPython on that workload while the portable profile did not; the repository publishes the flags, timings, and output check rather than implying a universal speedup.

**Technical feedback I'm looking for:** which semantic gap should be stress-tested next, and what would you need to see before trusting a Python-to-native compiler with a real project?

## Community-specific edits before posting

- **r/Compilers:** lead with the comprehension-scope or integer-specialization design question; include a small code example and the relevant test/implementation links.
- **Hacker News / Show HN:** keep the demo command near the top, state preview status plainly, include the architecture diagram and limitations, and avoid benchmark headline claims.
- **Python forums:** focus on the supported subset and request a concrete compatibility case; do not present it as a replacement for CPython.
