# Regression test for a type-inference ordering bug: a module-level (or
# function-level) variable assigned a user function's result in one
# branch and a differently-kinded literal in another branch must widen
# to a dynamic (boxed) storage kind, not silently truncate the
# function's real native result to whichever branch's kind the
# whole-program fast-path pass happened to resolve first. See
# Codegen::run's second `inferAll` call (after `computeFastPaths`) for
# the fix.


def get_float():
    return 3.14159


if True:
    TOP_VAL = get_float()
else:
    TOP_VAL = -1
print(TOP_VAL)


def pick(flag):
    if flag:
        v = get_float()
    else:
        v = -7
    return v


print(pick(True))
print(pick(False))
