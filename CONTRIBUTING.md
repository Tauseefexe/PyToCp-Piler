# Contributing

Thanks for helping improve PyToCp-Piler. The project supports a documented subset of Python, not all of CPython; check [`DOCUMENTATION.md`](DOCUMENTATION.md) §§8–11 before relying on or proposing behavior. Input files for this Python transpiler must use the `.py` extension; `.mx` and `.max` are reserved for the future Max language.

## Build and test

Requirements are a C++23-capable GCC or Clang toolchain, `make`, and Python 3.13 for the CPython differential suite.

```sh
make native
make test
```

The test runner takes each top-level `.py` fixture in `examples/`, runs it with PyToCp-Piler and CPython, then compares stdout, stderr, and exit status. Please include a small reproducer for behavior changes and verify it against CPython where applicable.

## Pull requests

- Explain the user-visible behavior and the relevant documented scope.
- Add or update a focused `.py` example in `examples/` for semantic changes.
- Run the relevant checks and report their exact result; don't claim compatibility beyond what was tested.
- Update `DOCUMENTATION.md` when supported behavior or a disclosed limitation changes. Keep `README.md` as a concise overview.
- Avoid committing generated binaries, local build output, scratch files, or machine-specific benchmark results.

The project is licensed under MIT; see [`LICENSE`](LICENSE). Before reusing third-party code or assets in a contribution, confirm they can be distributed under compatible terms and retain any required notices.
