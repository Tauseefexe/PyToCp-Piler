---
layout: default
title: PyToCp-Piler technical articles
description: Compiler-engineering notes on Python-to-C++ code generation, lexical scopes, and safe specialization.
permalink: /articles/
---

# Technical articles

These technical notes focus on implementation trade-offs and link to the corresponding source and regression fixtures.

1. [A Python comprehension is a scope: implementing target isolation in a transpiler](./comprehensions-as-scopes/) — synthetic scope nodes, closure cells, leftmost-iterable timing, and walrus routing.
2. [Fast paths without changing Python integers](./fast-paths-with-correct-fallbacks/) — boxed `pyrt::Val`, guarded specialization, generic fallback, and benchmark evidence.

Feedback on implementation trade-offs is welcome through the repository's issue tracker or Discussions if enabled.
