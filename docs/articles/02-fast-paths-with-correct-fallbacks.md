---
layout: default
title: "Fast paths without changing Python integers"
description: "A correctness-first approach to specializing dynamic Python code in a C++23 transpiler."
permalink: /articles/fast-paths-with-correct-fallbacks/
---

# Fast paths without changing Python integers

A native compiler is most tempting when a loop looks numeric. It is also where a transpiler can silently break Python. In C++, an `int64_t` addition wraps or overflows according to the operation and compiler rules; a Python `int` grows to arbitrary precision. Replacing one with the other is not an optimization if the answer changes at the boundary.

PyToCp-Piler treats specialization as an additional route, not as permission to narrow the language.

## Keep the general representation honest

The generic runtime value is `pyrt::Val`. Integer arithmetic uses checked helpers that preserve Python's BigInt behavior when values leave the small-integer range. The generic call path remains available when a caller has an unexpected type or shape.

This representation has a cost: dynamic dispatch and boxed-value operations can dominate a tight loop. The answer is not to change every integer to a machine word. It is to prove a narrower fact about a particular function or call path, then keep the original semantics as the fallback.

## Specialize only after collecting evidence

The compiler's analysis gathers assignments, reads, call sites, and rebinding behavior before choosing a fast path. A function that has incompatible call shapes, a parameter that can change kind, or a return path that does not agree stays on generic dispatch. Eligible float/bool specializations can use native C++ storage while the generic entry point remains available.

Guarded int64 paths are narrower still. They need a proof that the relevant values remain in range, and the generated code must fall back to the boxed implementation when an input or intermediate result violates that proof. This is an optimization of a proven-safe case, not a new definition of Python's integer type.

The compiler also recognizes a small FFI accumulation shape for a known `c_int` signature. It checks a worst-case sum bound before making native calls; an unsafe input takes the generic `Val` path. The pattern is intentionally specific because widening its recognizer without stronger proofs would turn a fast path into a correctness risk.

## Differential tests are part of the optimization

A fast path should be checked against the same Python program on CPython, including edge values and a fallback path. PyToCp-Piler's examples `fastpath.py` and `fastpath_reassignment.py` exercise both specialization and reassignment behavior. The FFI tests compare a generated program with CPython and a direct C fixture, and the benchmark harness refuses to report timings unless stdout and stderr match exactly.

That output check matters. A benchmark that is faster but computes a different result is not evidence for a compiler optimization.

## Measure the profile you actually ship

The checked-in benchmark computes a recursive Fibonacci sum and a trial-division prime count. On one Linux x86_64 sandbox host (Intel Xeon @ 2.60GHz, two visible CPUs), GCC 14.2.0 and CPython 3.15.2, a five-trial run measured medians of 9.965 seconds for CPython, 12.550 seconds for the portable `-O2 -flto` generated program, and 5.861 seconds for the machine-tuned `-O3 -march=native -flto -funroll-loops` program. Every output matched byte-for-byte.

That result is deliberately mixed: the portable profile was slower on this workload, while the local-CPU profile was faster. It says nothing universal about other programs, compilers, CPUs, or Python versions. Reproduce it with `TRIALS=5 PYTHON=/path/to/python3.15 CXX=g++ ./benchmark/run_benchmark.sh`, then measure your own workload.

## The engineering rule

A useful specialization has three parts: a conservative proof, a guard or explicit eligible call shape, and a correct generic fallback. If one of those is missing, the simpler implementation is usually the safer optimization.

**Feedback question:** Which proof obligations do you require before a dynamic language compiler emits fixed-width arithmetic? Do you use range analysis, profile-guided guards, deoptimization, or a different representation strategy?
