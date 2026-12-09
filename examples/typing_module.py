from typing import (
    List, Dict, Tuple, Set, FrozenSet, Optional, Union, Any, Callable,
    TypeVar, Generic, Protocol, NamedTuple, TypedDict, overload, cast,
    NewType, ClassVar, Final, Literal, TYPE_CHECKING, runtime_checkable,
)

def add(x: int, y: int) -> int:
    return x + y

print(add(2, 3))

def process(items: List[int], mapping: Dict[str, int]) -> Optional[int]:
    total: int = 0
    for i in items:
        total += i
    return total

print(process([1, 2, 3], {"a": 1}))

x: Union[int, str] = 5
y: Any = "hello"
print(x, y)

T = TypeVar("T")

class Stack(Generic[T]):
    def __init__(self) -> None:
        self.items: List[T] = []
    def push(self, item: T) -> None:
        self.items.append(item)
    def pop(self) -> T:
        return self.items.pop()

s = Stack()
s.push(1)
s.push(2)
print(s.pop())
print(s.pop())

@runtime_checkable
class Readable(Protocol):
    def read(self) -> str: ...

class MyReader(Readable):
    def read(self) -> str:
        return "data"

def use_reader(r: Readable) -> str:
    return r.read()

print(use_reader(MyReader()))
print(isinstance(MyReader(), Readable))

class Point(NamedTuple):
    x: int
    y: int = 0

p = Point(3, 4)
print(p)

class Movie(TypedDict):
    name: str
    year: int

m: Movie = {"name": "Dune", "year": 2021}
print(m)
m2 = Movie(name="Arrival", year=2016)
print(m2)

@overload
def combine(a: int, b: int) -> int: ...
@overload
def combine(a: str, b: str) -> str: ...
def combine(a, b):
    return a + b

print(combine(1, 2))
print(combine("a", "b"))

def identity(v: T) -> T:
    return cast(T, v)

print(identity(42))

UserId = NewType("UserId", int)
uid = UserId(5)
print(uid, type(uid))

MAX_SIZE: Final = 100
print(MAX_SIZE)

Mode = Literal["r", "w"]
def open_mode(m: Mode) -> None:
    print(m)
open_mode("r")

print(TYPE_CHECKING)

class Config:
    value: ClassVar[int] = 10

print(Config.value)
