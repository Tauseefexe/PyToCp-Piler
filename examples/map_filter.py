# map()/filter(), now unblocked by first-class function values (lambdas,
# named functions, and the common single-argument builtins can all be
# passed around and called dynamically). Both eagerly materialize a real
# `list` (same disclosed narrowing as comprehensions/generator expressions
# - observably identical to CPython for every consumption pattern here).

doubled = list(map(lambda x: x * 2, [1, 2, 3]))
print(doubled)

positives = list(filter(lambda x: x > 0, [-1, 2, -3, 4]))
print(positives)

truthy_only = list(filter(None, [0, 1, "", "a", None, 2]))
print(truthy_only)

lengths = list(map(len, ["a", "bb", "ccc"]))
print(lengths)

def square(x):
    return x * x
print(list(map(square, [1, 2, 3, 4])))
