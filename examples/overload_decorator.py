def overload(f):
    return f

@overload
def foo(x: int) -> int: ...
@overload
def foo(x: str) -> str: ...
def foo(x):
    return x

print(foo(1))
print(foo("hi"))

class Box:
    @overload
    def get(self, x: int) -> int: ...
    def get(self, x):
        return x * 2

b = Box()
print(b.get(5))
