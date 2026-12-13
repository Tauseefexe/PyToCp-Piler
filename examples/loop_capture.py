# The classic "freeze the current loop variable" idiom (`lambda i=i: ...` /
# `def f(i=i): ...`) used to crash with a TypeError (the default read the
# parameter's own not-yet-bound slot instead of the outer loop variable) -
# now fixed when written as a plain statement inside a `for`/`while` loop's
# body, including nested inside a function. (Not yet fixed when the lambda
# is written directly as a comprehension's element/value expression - see
# left.md's disclosed narrowing for that narrower remaining gap.)

funcs = []
for i in range(5):
    funcs.append(lambda i=i: i * i)
print([f() for f in funcs])            # [0, 1, 4, 9, 16]


def make_funcs():
    out = []
    for i in range(5):
        out.append(lambda i=i: i * i)
    return out


print([f() for f in make_funcs()])     # [0, 1, 4, 9, 16]

defs = []
for i in range(4):
    def squared(i=i):
        return i * i
    defs.append(squared)
print([f() for f in defs])             # [0, 1, 4, 9]
