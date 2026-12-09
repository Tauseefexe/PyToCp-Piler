# Benchmark

`bench.py` computes the sum of `fib(0..31)` via naive recursion, plus a
trial-division prime count up to 2,000,000 — a mix of deep recursion and a
tight numeric loop, both operating on a function parameter the whole-program
fast-path analysis can specialize to native `int`/`bool`.

Reproduce:
```sh
make native
./build/pytocppiler transpile benchmark/bench.py -o /tmp/bench.generated.cpp
g++ -std=c++23 -O3 -march=native -flto -funroll-loops -Iruntime /tmp/bench.generated.cpp -o /tmp/bench_native
g++ -std=c++23 -O2 -flto -Iruntime /tmp/bench.generated.cpp -o /tmp/bench_portable

time python3 benchmark/bench.py
time /tmp/bench_portable
time /tmp/bench_native
```

A three-run measurement in this sandbox (GCC 14.2.0, CPython 3.13.18)
produced byte-identical stdout and stderr across CPython and both generated
executables. Median wall times, with the observed range, were:

| Build                                                 | Median wall time (range) | Speedup |
|--------------------------------------------------------|-------------------------:|--------:|
| CPython 3.13.18                                         | 9.74 s (9.68–9.82 s)     | 1.00x |
| Transpiled, portable `-O2 -flto`                        | 1.97 s (1.95–1.98 s)     | 4.93x |
| Transpiled, `-O3 -march=native -flto -funroll-loops`    | 1.47 s (1.47–1.54 s)     | 6.62x |

Speedups are ratios of the medians. These sandbox-specific results are not
performance guarantees. Earlier documented results near 28x were not
reproduced by this checkout and are not claimed here; remeasure on the
target machine before making performance claims. The commands above
reproduce the test.
