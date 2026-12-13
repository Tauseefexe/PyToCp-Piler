# PEP 695 generics (type params are erased, not enforced - syntax support only)
def first(items: list) -> object:
    return items[0]


def identity[T](x: T) -> T:
    return x


class Box[T]:
    def __init__(self, value: T):
        self.value: T = value

    def get(self) -> T:
        return self.value


type IntList = list


b = Box(42)
print(b.get())
print(identity("hello"))
nums: IntList = [1, 2, 3]
print(nums)


# metaclass keyword accepted syntactically
class Base:
    pass


class WithMeta(Base, metaclass=type):
    pass


print("metaclass class defined ok:", type(WithMeta()))


# bare variable annotations (PEP 526), including class-body field declarations
class Point:
    x: int
    y: int

    def __init__(self, x, y):
        self.x = x
        self.y = y


def scale(p: Point, factor: int) -> Point:
    result: Point
    result = Point(p.x * factor, p.y * factor)
    return result


p1 = Point(2, 3)
p2 = scale(p1, 5)
print(p2.x, p2.y)


# parenthesized multi-item 'with' (PEP 617)
class Resource:
    def __init__(self, name):
        self.name = name

    def __enter__(self):
        print("open", self.name)
        return self

    def __exit__(self, exc_type, exc, tb):
        print("close", self.name)
        return False


with (Resource("a") as a, Resource("b") as b):
    print("using", a.name, b.name)


# semicolons and single-line compound statements
x = 1; y = 2; print(x + y)
if x < y: print("less")
else: print("not less")


# raise ... from
class WrapError(Exception):
    pass


def risky():
    try:
        1 / 0
    except ZeroDivisionError as e:
        raise WrapError("wrapped") from e


try:
    risky()
except WrapError as e:
    print("caught:", e, "| cause:", e.__cause__)
