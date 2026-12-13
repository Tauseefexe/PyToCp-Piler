# Examples and feature demos

The `.py` files in this directory serve two purposes: runnable demos and CPython-differential regression fixtures. Most are discovered by `tests/run_tests.sh`; focused files under `examples/known_limitations/` demonstrate documented gaps and are intentionally handled separately.

## Start here

| Goal | Example |
|---|---|
| First run and basic output | [`basics.py`](./basics.py) |
| Variables, branching, loops | [`variables.py`](./variables.py), [`if_elif_else.py`](./if_elif_else.py), [`loops.py`](./loops.py) |
| Functions and argument binding | [`functions.py`](./functions.py), [`arg_binding.py`](./arg_binding.py), [`spread_args.py`](./spread_args.py) |
| Dynamic values and Python integers | [`dynamic_typing.py`](./dynamic_typing.py), [`bignum.py`](./bignum.py), [`bignum_edges.py`](./bignum_edges.py) |
| Closures, lambdas, and decorators | [`nested_closures.py`](./nested_closures.py), [`lambda.py`](./lambda.py), [`decorators.py`](./decorators.py) |

## Feature map

- **Control flow and expressions:** `loops.py`, `walrus.py`, `ternary_and_unpack.py`, `bitwise_ops.py`, `modern_syntax.py`
- **Containers and comprehensions:** `containers.py`, `dict_set_stress.py`, `comprehensions.py`, `starred_unpack.py`, `slice_assign.py`
- **Classes and object protocols:** `classes.py`, `multiple_inheritance.py`, `descriptors.py`, `dunder_protocol.py`, `slots_class.py`, `namedtuple_class.py`
- **Exceptions and context managers:** `exceptions.py`, `exception_groups.py`, `implicit_exception_context.py`, `with_stmt.py`, `contextmanager.py`
- **Pattern matching:** `match_stmt.py`, `dotted_class_pattern.py`
- **Generators and async:** `generators.py`, `async_await.py`, `async_iterator_laziness.py`
- **String and built-in behavior:** `fstrings_is_in.py`, `fstring_debug.py`, `builtins_batch.py`, `attribute_builtins.py`
- **Standard-library shims:** `math_module.py`, `json_module.py`, `re_module.py`, `collections_module.py`, `itertools_module.py`, `functools_module.py`, `enum_full.py`
- **Compiler optimization demos:** `fastpath.py`, `fastpath_reassignment.py`; performance measurement lives separately in [`../benchmark/`](../benchmark/README.md)

The list is representative, not a complete feature contract. Consult [`../DOCUMENTATION.md`](../DOCUMENTATION.md) for the maintained feature matrix and per-feature limitations.

## Run an example

From the repository root:

```sh
make native
./build/pytocppiler run examples/basics.py
./build/pytocppiler check examples/match_stmt.py
```

To run the differential suite against a chosen CPython interpreter:

```sh
PYTHON=/path/to/python3.15 make test
```
