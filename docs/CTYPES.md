# Native FFI / `ctypes` subset

> **Experimental:** this is an initial scalar FFI slice, not a drop-in replacement for CPython's `ctypes`. The included fixture passes host and Windows x64 MinGW/Wine differential tests, and selected broad regressions pass; the full compatibility surface has not been validated. A host microbenchmark is recorded below, but it is machine-specific and does not establish Windows performance.

## Supported source shape

The initial compiler-recognized form uses a literal library path and literal ABI declarations at module level:

```python
import ctypes as ct

lib = ct.CDLL("example.dll")
lib.add.argtypes = [ct.c_int, ct.c_int]
lib.add.restype = ct.c_int
result = lib.add(20, 22)
```

Simple `from ctypes import CDLL as ...` and scalar-type aliases are also recognized. The path must be a string literal. Each function's `.argtypes` must be assigned once as a literal list or tuple before its calls; `.restype` is optional and may be assigned once. If omitted, it defaults to `c_int`, as in CPython. The generated program tracks when those declaration statements execute and raises `TypeError` if a typed call runs before its required declarations. Calls using ordinary positional arguments with the declared arity take the generated typed-call path. Calls involving `*args`, `**kwargs`, keyword arguments, or a different static argument count use generic call dispatch. Fewer than the declared number of arguments raise `TypeError`; conversion failures are surfaced as `ctypes.ArgumentError`. Extra scalar values are checked with ctypes-style default conversions and are not forwarded by the fixed-arity thunk, so variadic native functions remain unsupported.

Supported ABI declarations:

| ctypes declaration | Native ABI type | Boundary behavior |
|---|---|---|
| `c_int` | signed 32-bit integer | Accepts Python `int`/`bool`; narrows with 32-bit wrapping. Ordinary Python integers use the boxed `Val` representation; separate guarded int64 specializations cover proven-safe integer bodies, including the narrowly recognized accumulation loop described below. |
| `c_double` | C `double` | Accepts Python `int`, `bool`, or `float` and converts at the native boundary. |
| `c_bool` | C/C++ `bool` | Converts using Python truthiness. |
| `c_char_p` | `const char*` | Accepts `bytes` or `None`; returns are copied through the first NUL byte, and a null pointer becomes `None`. Native code must not retain an input pointer past the call unless it copies the bytes. |
| `None` as `.restype` | `void` | Native return value is discarded and Python `None` is returned. |

The generic call wrapper is **not** the dynamic-signature fallback: it only dispatches calls whose ABI signature was already proven from literal declarations. Missing or runtime-built signatures receive a compile-time diagnostic rather than an ABI guess. The libffi-based fallback is still planned.

## Platform and loading behavior

Windows x64 is the primary target. The runtime uses `LoadLibraryA`/`GetProcAddress`, caches library handles for process lifetime, and caches a typed function pointer at each generated call site. `CDLL` and `WinDLL` are both accepted for this x64 slice, where the Windows x64 ABI uses the same platform calling convention. Non-ASCII DLL path handling and 32-bit Windows calling-convention differences are not yet covered.

POSIX `dlopen`/`dlsym` support exists to make host differential tests practical. On Linux, the CLI links generated programs with `-ldl`; when compiling generated C++ manually, link `-ldl` on Linux if your libc/toolchain requires it.

## Not supported yet

Dynamic library paths, runtime-mutated/unknown signatures, structures/unions, pointers beyond `c_char_p`, arrays, buffers, `byref`, callbacks, variadic functions, `errno`/`GetLastError` helpers, `PyDLL`/`pythonapi`, `py_object`, and general CPython-compatible pointer ownership. These require separate implementation and tests. In particular, calls with unknown signatures do not currently fall back to libffi.

## Safety and performance

Calling a native library is unsafe: native code can read/write invalid memory, corrupt the process, or terminate it. This bridge is not a sandbox. General Python integers use `pyrt::Val` and retain arbitrary-precision behavior. The compiler may emit guarded int64 specializations for restricted, proven-safe bodies; out-of-range inputs or arithmetic overflow fall back to the generic `Val` implementation.

One FFI hot-loop shape has an additional narrow optimization: a one-parameter function with `total = 0`, `for i in range(count): total += lib.fn(i, ...)`, and `return total`. The direct call must use a known `c_int`-returning signature with `c_int` arguments; those arguments must be the loop-local integer or literals/eligible local integer values. The generated kernel uses a native int64 loop and accumulator plus the cached typed function pointer. Before any native calls, a guard bounds the worst-case sum; if the count does not fit or the sum could overflow, execution uses the generic Python-int body instead. Other loop/call shapes remain on the regular typed-call path.

The known-signature path caches the resolved function pointer and avoids per-call symbol lookup/libffi dispatch. A non-gating microbenchmark compares calls to the same `ffi_add_i32` shared-library function from direct C++, generated code, and CPython `ctypes`. Its generated Python loop is intentionally recognized as the guarded native int64 accumulation kernel; it measures that optimized shape, **not** generic per-call typed-FFI dispatch overhead. Run `make bench-ctypes`; `FFI_BENCH_ITERS` and `FFI_BENCH_TRIALS` adjust the workload. The script checks a common checksum and reports compiler versions/flags, platform, medians, and throughput. Timings include process startup and are not a Windows performance measurement.

Latest timing-focused run (Linux x86_64, GCC 14.2.0, CPython 3.13.18; `-O3 -march=native -flto -funroll-loops -fno-plt`; 30,000,000 calls per run, five trials):

| Implementation | Median | Throughput |
|---|---:|---:|
| Generated guarded `c_int` kernel | **0.0527 s** | **569.26 M calls/s** |
| Direct C++ | **0.0541 s** | **554.91 M calls/s** |
| CPython `ctypes` | **21.9557 s** | **1.37 M calls/s** |

All implementations produced checksum `450000015000000`; the generated kernel was 416.62x faster than CPython `ctypes` in this run and was within about 3% of the optimized direct-C++ median. Before `-fno-plt` was enabled in both paths, a 30-million-call run measured 0.0549 s generated and 0.0826 s direct C++; the direct baseline then improved to 0.0541 s with the flag enabled. The updated harness compiles both native paths with the same Linux `-fno-plt` flags. These results indicate direct-C++-speed execution for this specialized shape, not a general speedup claim; timings are host-specific, include startup, and have no CI threshold. The quick default is 3 million calls; use `FFI_BENCH_ITERS=30000000` for a steadier runtime-focused comparison.
