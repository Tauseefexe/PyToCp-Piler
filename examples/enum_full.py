# Full `enum` module coverage: Flag/IntFlag bitwise combination, member
# aliases, the functional API (`Enum('Name', ...)` in all its forms), and
# `_missing_` value-lookup fallback - a real CPython differential test
# (see `Codegen::expandEnum`/`Codegen::expandFunctionalEnums` in
# src/compiler/codegen.cpp for the full design doc comments).
from enum import Enum, IntEnum, StrEnum, Flag, IntFlag, auto, unique

class Color(Flag):
    RED = auto()
    GREEN = auto()
    BLUE = auto()

c = Color.RED | Color.GREEN
print(c)
print(Color.RED in c)
print(Color.BLUE in c)
print(c.value)

class Perm(IntFlag):
    R = 4
    W = 2
    X = 1

p = Perm.R | Perm.W
print(p)
print(int(p))
print(p & Perm.R)

class Color2(Enum):
    RED = 1
    CRIMSON = 1
    GREEN = 2

print(Color2.RED is Color2.CRIMSON)
print(list(Color2))
print(len(Color2))

Animal = Enum('Animal', ['DOG', 'CAT', 'FISH'])
print(Animal.DOG)
print(Animal.DOG.value)
print(list(Animal))

Weekday = Enum('Weekday', 'MON TUE WED')
print(Weekday.TUE.value)

Status = IntEnum('Status', [('OK', 200), ('FAIL', 500)])
print(Status.OK.value, Status.FAIL.value)

StatusD = Enum('StatusD', {'A': 1, 'B': 2})
print(StatusD.A.value, StatusD.B.value)

class Direction(Enum):
    NORTH = 1
    SOUTH = 2

    @classmethod
    def _missing_(cls, value):
        if isinstance(value, str):
            for m in Direction:
                if m.name.lower() == value.lower():
                    return m
        return None

print(Direction('north'))
try:
    Direction('nope')
except ValueError as e:
    print("ValueError:", e)
