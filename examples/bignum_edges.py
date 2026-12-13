# Focused CPython differential coverage for BigInt runtime boundaries,
# byte-conversion APIs, and large integer match/enum values.
from enum import Enum, IntFlag, auto


def classify_decimal(value):
    match value:
        case 1267650600228229401496703205376:
            return "positive decimal"
        case -1267650600228229401496703205376:
            return "negative decimal"
        case _:
            return "other"


def classify_radix(value):
    match value:
        case 0xFFFFFFFFFFFFFFFFFFFF:
            return "positive hex"
        case -0xFFFFFFFFFFFFFFFFFFFF:
            return "negative hex"
        case _:
            return "other"


print(classify_decimal(2 ** 100))
print(classify_decimal(-(2 ** 100)))
print(classify_radix(0xFFFFFFFFFFFFFFFFFFFF))
print(classify_radix(-0xFFFFFFFFFFFFFFFFFFFF))

# Dynamic values must not be narrowed to int64 when they flow into a local
# that initially held a small int, including assignment, augmented
# assignment, and walrus assignment (the codegen's native-int boundaries).
def reassign_bigint(value):
    current = 1
    current = value
    return current


def add_bigint(value):
    current = 1
    current += value
    return current


def walrus_bigint(value):
    current = 1
    return (current := value)


print("BigInt assignment", reassign_bigint(2 ** 100))
print("BigInt augmented assignment", add_bigint(2 ** 100))
print("BigInt walrus", walrus_bigint(2 ** 100))


class BigEnum(Enum):
    FIRST = 1267650600228229401496703205376
    NEXT = auto()


class BigFlag(IntFlag):
    FIRST = 1 << 100
    NEXT = auto()


print(BigEnum.FIRST.value)
print(BigEnum.NEXT.value)
print(BigFlag.FIRST.value)
print(BigFlag.NEXT.value)


def show(label, action):
    try:
        print(label, "=>", action())
    except Exception as error:
        print(label, type(error).__name__ + ":", error)


print("int.from_bytes default", int.from_bytes(b"\x01\x02"))
print("int.from_bytes iterable", int.from_bytes([1, 2]))
print("int.from_bytes signed", int.from_bytes(b"\x80", "big", signed=True))
print("bool.from_bytes zero", bool.from_bytes(b"\x00"))
print("bool.from_bytes nonzero", bool.from_bytes(b"\x02"))
print("int.to_bytes default", (3).to_bytes())
print("int.to_bytes signed min", (-128).to_bytes(1, "big", signed=True))
print("bool.to_bytes", True.to_bytes(1, "little"))
print("int.to_bytes unbound", int.to_bytes(3, 2, "little"))

show("bytes huge positive length", lambda: bytes(10 ** 100))
show("bytes huge negative length", lambda: bytes(-(10 ** 100)))
show("bytes invalid byte", lambda: bytes([10 ** 100]))
show("from_bytes invalid byte", lambda: int.from_bytes([10 ** 100], "big"))
show("from_bytes str", lambda: int.from_bytes("12", "big"))
show("from_bytes missing bytes", lambda: int.from_bytes())
show("to_bytes unsigned negative", lambda: (-1).to_bytes(1, "big"))
show("to_bytes signed overflow", lambda: (-129).to_bytes(1, "big", signed=True))
show("to_bytes missing self", lambda: int.to_bytes())
show("to_bytes invalid self", lambda: int.to_bytes("x", 1))
show("bytes negative count", lambda: bytes(-1))
show("complex huge positive exponent", lambda: (1 + 1j) ** (2 ** 100))
show("complex huge negative exponent", lambda: (1 + 1j) ** -(2 ** 100))
show("complex integer exponent 101", lambda: (1 + 1j) ** 101)
show("complex float exponent 101", lambda: (1 + 1j) ** 101.0)
show("complex exponent too large for float", lambda: (1 + 1j) ** (2 ** 1024))

class ByteIndex:
    def __index__(self):
        return 255


print("bytes index protocol", bytes([ByteIndex()]))
