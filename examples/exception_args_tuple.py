class MyError(Exception):
    pass

try:
    raise MyError("bad thing", 42, [1,2])
except MyError as e:
    print(repr(e))
    print(str(e))
    print(e.args)
    print(e.args[1] + 1)

try:
    try:
        raise ValueError(1, 2, 3)
    except ValueError as e:
        raise
except ValueError as e2:
    print(repr(e2))
    print(e2.args)

try:
    raise ValueError()
except ValueError as e:
    print(repr(e))
    print(str(e))
    print(e.args)

def f():
    try:
        raise RuntimeError("chained", 99)
    except RuntimeError as e:
        raise TypeError("outer") from e

try:
    f()
except TypeError as e:
    print(repr(e))
    print(repr(e.__cause__))
    print(e.__cause__.args)
try:
    [1,2,3][10]
except IndexError as e:
    print(repr(e), e.args)

try:
    x = 1 / 0
except ZeroDivisionError as e:
    print(repr(e), e.args)

try:
    {}.pop('missing')
except KeyError as e:
    print(repr(e), e.args)

try:
    raise ValueError("just one")
except ValueError as e:
    print(repr(e), e.args, str(e))

s = {1,2}
try:
    s.remove(5)
except KeyError as e:
    print(repr(e), e.args)
