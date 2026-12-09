# `del <name>` - plain local-variable unbinding (not just item/slice
# deletion, which examples/assert_del_chained_rawstr.py already covers).
# Reuses the UnboundLocalError bound-flag mechanism: `del` on an ordinary
# function-local flips its bound flag back off, so any read before a
# fresh re-assignment raises UnboundLocalError exactly like CPython,
# including on an already-deleted name (a double `del`).

def basic():
    x = 5
    print(x)
    del x
    try:
        print(x)
    except UnboundLocalError as e:
        print("caught:", e)
    x = 10  # rebinding after del works completely normally
    print(x)


def double_delete():
    x = 1
    del x
    try:
        del x
    except UnboundLocalError as e:
        print("caught double-del:", e)


def delete_before_assignment():
    # `del x` on a name that's a local of the whole function (assigned
    # later) but never actually bound yet also raises UnboundLocalError -
    # not some other error - matching CPython exactly.
    try:
        del x
    except UnboundLocalError as e:
        print("caught:", e)
    x = 1


def multi_target():
    a, b = 1, 2
    del a, b
    try:
        print(a)
    except UnboundLocalError as e:
        print("caught a:", e)
    try:
        print(b)
    except UnboundLocalError as e:
        print("caught b:", e)


def after_loop_accumulator():
    total = 0
    for i in range(3):
        total += i
    del total
    try:
        print(total)
    except UnboundLocalError as e:
        print("caught total:", e)


def inside_if():
    val = 42
    print(val)
    if True:
        del val
    try:
        print(val)
    except UnboundLocalError as e:
        print("caught val:", e)


basic()
double_delete()
delete_before_assignment()
multi_target()
after_loop_accumulator()
inside_if()
