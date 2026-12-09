# A `lambda` nested inside a list/set/dict comprehension or generator
# expression (in the iterable, an `if` filter, or the result/key/value
# expression) must be freshly (re-)created on every relevant pass through
# the comprehension, with its own parameter defaults evaluated at THAT
# exact moment - exactly like a `lambda` written inside a plain `for` loop
# body already works. This is the classic `lambda i=i: ...` idiom for
# freezing a loop variable's current value against Python's usual late-
# binding closure trap, now verified working when the loop is a
# comprehension rather than a real `for` statement.

def basic_list_comp_lambda():
    fns = [lambda i=i: i * i for i in range(5)]
    return [f() for f in fns]

def dict_comp_lambda():
    d = {i: (lambda i=i: i * i) for i in range(5)}
    return [d[k]() for k in sorted(d.keys())]

def genexp_lambda():
    fns = list(lambda i=i: i for i in range(4))
    return [f() for f in fns]

def nested_clause_with_filter_lambda():
    fns = [lambda x=x, y=y: x + y
           for x in range(3) for y in range(3) if (x + y) % 2 == 0]
    return [f() for f in fns]

def lambda_inside_lambda_inside_comp():
    adders = [lambda x=x: (lambda y: x + y) for x in range(3)]
    return [f()(10) for f in adders]

def nested_comprehension_with_lambda():
    matrix = [[lambda j=j: i * 10 + j for j in range(2)] for i in range(2)]
    return [[f() for f in row] for row in matrix]

def condition_itself_contains_a_lambda():
    evens = [lambda x=x: x for x in range(6) if (lambda t=x: t % 2 == 0)()]
    return [f() for f in evens]

def frozen_default_vs_live_closure():
    # `i` is frozen per-iteration via the default; `base` is NOT frozen
    # (no default for it), so every closure reads whatever `base` holds
    # at CALL time, not at comprehension time - exactly like a plain
    # `for` loop's lambda already behaves.
    base = 100
    fns = [lambda i=i: base + i for i in range(3)]
    base = 999
    return [f() for f in fns]

def comprehension_lambda_inside_a_function():
    # Same mechanism, but the comprehension lives inside a real function
    # body (a non-module-level scope) rather than directly at module
    # level - exercises the exact same hoisting/scope-building path one
    # level deeper.
    return [f() for f in [lambda i=i: i * i for i in range(4)]]

print(basic_list_comp_lambda())
print(dict_comp_lambda())
print(genexp_lambda())
print(nested_clause_with_filter_lambda())
print(lambda_inside_lambda_inside_comp())
print(nested_comprehension_with_lambda())
print(condition_itself_contains_a_lambda())
print(frozen_default_vs_live_closure())
print(comprehension_lambda_inside_a_function())
