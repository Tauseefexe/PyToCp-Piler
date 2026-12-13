# Benchmark

`bench.py` computes the sum of `fib(0..31)` via naive recursion, plus a
trial-division prime count up to 2,000,000 — deep recursion and a tight
integer loop. Integer parameters, locals, and results remain `pyrt::Val`.
Checked small-int operations preserve BigInt promotion; fused comparison
helpers avoid short-lived intermediate Vals in hot predicates. Specialized
constant `+=` updates and fast-range assignments reuse a boxed `K::Int`
payload where safe, with exact BigInt/generic fallbacks. Proven float/bool
specializations use native C++ storage.

Reproduce:
```sh
make native
./build/pytocppiler transpile benchmark/bench.py -o /tmp/bench.generated.cpp
g++ -std=c++23 -O3 -march=native -flto -funroll-loops -Iruntime /tmp/bench.generated.cpp -o /tmp/bench_native
g++ -std=c++23 -O2 -flto -Iruntime /tmp/bench.generated.cpp -o /tmp/bench_portable

PYTHON=${PYTHON:-python3}  # set to the interpreter you want to compare against
time "$PYTHON" benchmark/bench.py
time /tmp/bench_portable
time /tmp/bench_native

# Optional, workload-specific GCC PGO build (retrain for your own workload)
PROFILE=/tmp/bench-pgo-data
rm -rf "$PROFILE"
g++ -std=c++23 -O3 -march=native -flto -funroll-loops -fprofile-generate="$PROFILE" -Iruntime /tmp/bench.generated.cpp -o /tmp/bench_pgo
/tmp/bench_pgo >/dev/null
g++ -std=c++23 -O3 -march=native -flto -funroll-loops -fprofile-use="$PROFILE" -fprofile-correction -Iruntime /tmp/bench.generated.cpp -o /tmp/bench_pgo
time /tmp/bench_pgo
```

A five-run sample of the boxed-integer implementation on 2026-11-06
(GCC 14.2.0, CPython 3.15.2) produced byte-identical stdout and stderr
for all three builds in all paired runs. Timings:

| Build | Median wall time (range) | Relative speed vs CPython |
|---|---:|---:|
| CPython 3.15.2 | 6.896 s (6.844–6.992 s) | 1.00x |
| Generated C++ `-O3 -march=native -flto -funroll-loops` | 0.891 s (0.858–0.909 s) | 7.74x |
| Generated C++ with those flags + workload-trained GCC PGO | 0.807 s (0.784–0.836 s) | 8.55x |

The PGO profile was trained on this exact benchmark, so that row is
workload-specific. These sandbox results are not general performance
guarantees; profile representative production inputs and remeasure on the
target machine/compiler before extrapolating.
