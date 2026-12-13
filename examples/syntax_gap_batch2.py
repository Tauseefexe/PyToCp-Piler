# Regression coverage for a batch of real-world Python syntax gaps found
# and fixed while transpiling genuine CPython stdlib modules (Ellipsis
# literal, __all__ cross-module collisions, nested/conditional imports,
# leading-dot float literals, bare-tuple for-loop iterables, chained
# assignment combined with tuple-unpacking, and single-element
# tuple-unpack targets).

# --- Ellipsis literal ---
x = ...
print(x)
print(type(...))
print(repr(...))
print(... is ...)


def stub():
    ...


stub()


# --- leading-dot float literals ---
print(.05)
print(min(3, 2, .05))
print(.5e3)


# --- bare-tuple for-loop iterable (no parentheses) ---
for exception in 1, 2, 3, "four":
    print(exception)


# --- chained assignment combined with tuple-unpacking ---
h = [10, 20, 30]
value, order, nxt = s = h
print(value, order, nxt)
print(s)

# --- single-element tuple-unpack target ---
a, = (99,)
print(a)


# --- nested import inside a function (function-local module alias) ---
def use_helper():
    import import_helper
    return import_helper.square(6)


print(use_helper())
print(use_helper())


# --- nested import inside a top-level conditional (real module global) ---
if True:
    import import_helper as ih2
    TOP_VAL = ih2.PI
else:
    TOP_VAL = -1
print(TOP_VAL)

for i in range(2):
    import import_helper as ih3
    print(ih3.PI + i)
