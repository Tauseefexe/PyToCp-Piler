# CPython 3.15 / PEP 810: explicit lazy-import grammar.
# PyToCp-Piler currently lowers these to its existing import mechanism (the
# imported module is expanded eagerly at transpile/runtime initialization),
# but preserves the import and binding syntax.

lazy import python315_lazy_helper as lazy_helper
lazy from python315_lazy_helper import MESSAGE as lazy_message

print(lazy_helper.VALUE)
print(lazy_message)

# `lazy` remains an ordinary identifier everywhere outside the two import
# statement forms where it acts as PEP 810's soft keyword.
lazy = "still an ordinary name"
print(lazy)

# PEP 810 permits lazy imports in module-scope control-flow suites.
if True:
    lazy import python315_lazy_helper as nested_lazy
    print(nested_lazy.VALUE)
