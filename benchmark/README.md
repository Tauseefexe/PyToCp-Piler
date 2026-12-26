# Benchmark

`bench.py` computes the sum of `fib(0..31)` via naive recursion, plus a
trial-division prime count up to 2,000,000 — deep recursion and a tight
integer loop. Integer parameters, locals, and results remain `pyrt::Val`.
Checked small-int operations preserve BigInt promotion; fused comparison
helpers avoid short-lived intermediate Vals in hot predicates. Specialized
constant `+=` updates and fast-range assignments reuse a boxed `K::Int`
payload where safe, with exact BigInt/generic fallbacks. Proven float/bool
specializations use native C++ storage.

Reproduce on Linux with GCC (the harness rebuilds the compiler, emits C++, compiles portable and native targets, runs each program for every trial, verifies exact stdout/stderr against CPython, and reports median/range wall time):

```sh
TRIALS=5 PYTHON=/path/to/python3.15 CXX=g++ ./benchmark/run_benchmark.sh
```

`TRIALS`, `PYTHON`, `CXX`, `PORTABLE_FLAGS`, and `NATIVE_FLAGS` can be overridden. The timer includes each program's process startup. For manual inspection or non-GCC toolchains, use:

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

A five-trial sample used Linux 6.1 x86_64 (Intel Xeon @ 2.60GHz, two visible CPUs), GCC 14.2.0, and CPython 3.15.2. The exact capture date is omitted pending timestamp verification. The harness verified byte-identical stdout and stderr for every trial. Timings include each program's process startup:

| Build | Median wall time (range) | Relative speed vs CPython |
|---|---:|---:|
| CPython 3.15.2 | 9.965 s (9.806–10.026 s) | 1.00x |
| Generated C++ `-O2 -flto` | 12.550 s (12.435–12.663 s) | 0.79x |
| Generated C++ `-O3 -march=native -flto -funroll-loops` | 5.861 s (5.774–6.870 s) | 1.70x |

On this workload the portable build was slower than CPython, while the
machine-tuned build was faster. This is one host/workload measurement, not a
general performance guarantee. Re-run the harness on the target machine and
profile representative production inputs before extrapolating. PGO remains an
optional manual experiment and has no current release-result row.
