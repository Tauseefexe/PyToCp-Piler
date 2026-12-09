# `abc` module support: `ABC`/`ABCMeta` (both the base-class form and the
# `metaclass=ABCMeta` keyword form - both structurally recognized and
# stripped at parse time, see parser.cpp's parseClassStmt), `@abstractmethod`
# (composes with `@property`/`@staticmethod`/`@classmethod`), and real
# `__abstractmethods__`-style enforcement across multi-level inheritance
# (an abstract method only "resolves" once every subclass branch provides
# a concrete override - see runtime/pyrt.hpp's `outstandingAbstractMethods`).
# A real CPython differential test.
from abc import ABC, abstractmethod, ABCMeta

class Shape(ABC):
    @abstractmethod
    def area(self):
        ...

    def describe(self):
        return f"area={self.area()}"

class Circle(Shape):
    def __init__(self, r):
        self.r = r
    def area(self):
        return 3.14159 * self.r ** 2

c = Circle(2)
print(c.describe())

try:
    s = Shape()
except TypeError as e:
    print("TypeError:", e)


class Base(metaclass=ABCMeta):
    @abstractmethod
    def foo(self): ...
    @abstractmethod
    def bar(self): ...
    @abstractmethod
    def baz(self): ...

try:
    Base()
except TypeError as e:
    print("E1:", e)

class Mid(Base):
    def foo(self):
        return "foo"

try:
    Mid()
except TypeError as e:
    print("E2:", e)

class Leaf(Mid):
    def bar(self):
        return "bar"
    def baz(self):
        return "baz"

leaf = Leaf()
print(leaf.foo(), leaf.bar(), leaf.baz())

class WithAbsProp(ABC):
    @property
    @abstractmethod
    def value(self):
        ...

class Concrete(WithAbsProp):
    @property
    def value(self):
        return 42

print(Concrete().value)

try:
    WithAbsProp()
except TypeError as e:
    print("E3:", e)
