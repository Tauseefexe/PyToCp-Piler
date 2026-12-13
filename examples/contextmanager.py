from contextlib import contextmanager, suppress, nullcontext

@contextmanager
def managed(name):
    print(f"enter {name}")
    try:
        yield name.upper()
    except ValueError:
        print("caught ValueError inside")
    finally:
        print(f"exit {name}")

with managed("alice") as x:
    print("inside", x)

try:
    with managed("bob") as x:
        print("inside", x)
        raise ValueError("boom")
except ValueError:
    print("should not reach here if suppressed inside")

print("---")

with suppress(KeyError, ValueError):
    print("before raise")
    raise KeyError("oops")
print("after suppress")

with nullcontext(42) as v:
    print("nullctx", v)

@contextmanager
def simple():
    yield 1

with simple() as s:
    print("simple", s)

with simple():
    print("no as")
