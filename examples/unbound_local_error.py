# Exercises UnboundLocalError detection: reading a local before any
# assignment to it has executed raises exactly like real CPython - and,
# just as importantly, every legitimate bound-before-read pattern below
# must keep working completely unaffected.

g = "module global"


def sub_variant_1():
    # Local-only premature read: `x` is assigned later in this function
    # (making it a local for the WHOLE function, per Python's scoping
    # rule), so reading it here - before that assignment ever runs - is
    # UnboundLocalError, not a read of any enclosing/global `x`.
    try:
        print(x)
    except UnboundLocalError as e:
        print("caught:", e)
    x = 1
    print(x)


def sub_variant_2():
    # `g` is reassigned here without `global g`, making it a local of
    # this whole function - so the AugAssign read-before-write is also
    # UnboundLocalError (NOT a TypeError from touching the real module
    # global, and NOT silently reading the module global either).
    try:
        g += 1
    except UnboundLocalError as e:
        print("caught:", e)


def normal_accumulator():
    total = 0
    for i in range(5):
        total += i
    return total


def normal_comprehension():
    return [i * i for i in range(5)]


def normal_branch_merge(flag):
    if flag:
        y = 1
    else:
        y = 2
    return y


def normal_augassign():
    n = 10
    n += 5
    n -= 2
    return n


def normal_walrus():
    data = [1, 2, 3]
    if (count := len(data)) > 0:
        return count
    return 0


class _CM:
    def __enter__(self):
        return "resource"

    def __exit__(self, *exc):
        return False


def normal_with_as():
    with _CM() as r:
        pass
    return r


def normal_except_as():
    try:
        raise ValueError("boom")
    except ValueError as e:
        return str(e)


def normal_nested_closure():
    total = 0

    def inner():
        nonlocal total
        total += 1

    inner()
    inner()
    return total


sub_variant_1()
sub_variant_2()
print(normal_accumulator())
print(normal_comprehension())
print(normal_branch_merge(True), normal_branch_merge(False))
print(normal_augassign())
print(normal_walrus())
print(normal_with_as())
print(normal_except_as())
print(normal_nested_closure())
