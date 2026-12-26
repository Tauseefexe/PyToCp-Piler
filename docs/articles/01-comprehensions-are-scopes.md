---
layout: default
title: "A Python comprehension is a scope: implementing target isolation in a transpiler"
description: "How PyToCp-Piler models list-comprehension bindings, closures, and walrus targets while emitting C++23."
permalink: /articles/comprehensions-as-scopes/
---

# A Python comprehension is a scope: implementing target isolation in a transpiler

A comprehension looks like a loop written inside an expression:

```python
outer = "unchanged"
values = [outer * 2 for outer in range(3)]
```

But treating it as “just a loop” gets Python's binding rules wrong. In Python 3, the iteration variable belongs to the comprehension, not to the surrounding function or module. The expression to the right of the first `in` is the exception: it is evaluated in the enclosing scope. Closures may capture the comprehension variable, while a walrus expression in the body assigns to the nearest containing function or module scope.

Those rules are small in the language reference and cross-cutting in a compiler.

## Why a temporary C++ variable is not enough

One tempting lowering is to rename each target to a generated C++ local and emit a loop. That prevents a direct name collision, but it does not give the compiler a lexical scope to analyze. Free-variable collection, `global`/`nonlocal` resolution, lambda hoisting, and closure-cell selection still see the wrong owner.

For example:

```python
def make_callbacks():
    callbacks = [lambda: item for item in range(3)]
    return [callback() for callback in callbacks]
```

The lambdas must close over the comprehension's `item` cell. The name must not become a function local that changes later code in `make_callbacks`, and the callback-producing expression still has Python's late-binding behavior within the comprehension.

## Give the compiler a real scope node

PyToCp-Piler's code generator builds synthetic `ScopeNode`s for eager comprehensions before its local/free-variable analysis. The `Expr*` for each comprehension is mapped to the corresponding node. Targets become locals there; the body is analyzed with that node as its lexical owner; nested comprehensions create nested nodes.

The first iterable remains attached to the enclosing scope. Subsequent iterables, filters, targets, and the result expression are evaluated in the comprehension scope. This mirrors evaluation order and prevents a same-named target from hiding the iterable before the iterator is acquired.

Closure resolution then uses the same cell machinery as ordinary function locals. There is no separate “comprehension lambda” closure model to keep in sync.

## Walruses are deliberately routed outward

A synthetic scope is not a normal Python function scope for assignment expressions. In a comprehension body, `captured := value` binds in the nearest real containing function or module scope. A comprehension target is also not a legal walrus destination: CPython rejects an assignment expression that rebinds an active iteration variable.

The analysis therefore separates two questions:

1. Which names are local iteration targets? The synthetic comprehension scope owns them.
2. Which names are assigned by a walrus? The nearest real function/module scope owns those, subject to declared `global` or `nonlocal` rules and PEP 572 validation.

This distinction is why merely routing every assignment under a comprehension to one synthetic block would be wrong.

## Keep the eager and lazy cases distinct

List, set, and dict comprehensions materialize their result immediately. Generator expressions use an implicit scope too, but their later clauses and result are deferred until iteration. The outer iterable is still evaluated immediately. Sharing scope-analysis concepts is useful; collapsing their evaluation timing is not.

## Test the semantics, not just the output container

`examples/comprehension_scope_isolation.py` checks module and function targets, same-name outer iterables, unpacking, nested scopes, global/nonlocal shadowing, closure capture, and walrus writes. `examples/async_iterator_laziness.py` adds the same-name async-iterable case. The fixtures compare exact output with pinned CPython 3.15.2, and the syntax suite checks relevant accepted/rejected forms.

The test suite is evidence for those cases, not a proof of complete symbol-table compatibility. The broader differential suite remains the place to find interactions the focused fixtures missed.

## Takeaway

When a language construct introduces a binding boundary, model that boundary in the compiler's scope graph before inference, closure analysis, and code emission. A generated variable name can avoid collisions; only a real lexical-scope model can preserve who owns a binding, who captures it, and when it is evaluated.

**Feedback question:** In your compiler, do you represent comprehensions as synthetic scopes in the AST/scope graph, or lower them into helper functions? What trade-offs have you found for debug locations, closures, and nested comprehensions?
