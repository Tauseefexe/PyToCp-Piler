# CPython's class-creation rule: defining __eq__ without __hash__ disables
# hashing, including through inheritance, unless a subclass explicitly
# supplies its own __hash__.

class EqOnly:
    def __init__(self, value):
        self.value = value
    def __eq__(self, other):
        if not isinstance(other, EqOnly):
            return NotImplemented
        return self.value == other.value

left = EqOnly(4)
right = EqOnly(4)
print("equal", left == right)
print("hash slot", EqOnly.__hash__ is None, left.__hash__ is None)
try:
    left.__hash__()
except TypeError as error:
    print("slot call", str(error))
try:
    hash(left)
except TypeError as error:
    print("direct", str(error))
try:
    {left: "value"}
except TypeError as error:
    print("dict key", str(error))
try:
    {left}
except TypeError as error:
    print("set item", str(error))

# CPython 3.15 adds container context to any TypeError raised while hashing,
# including an unhashable value nested inside a tuple and an error raised by
# a user-defined __hash__ implementation.
try:
    {([],): "value"}
except TypeError as error:
    print("nested dict key", str(error))
try:
    {([],)}
except TypeError as error:
    print("nested set item", str(error))

class HashRaisesTypeError:
    def __hash__(self):
        raise TypeError("custom hash failure")

try:
    {HashRaisesTypeError(): "value"}
except TypeError as error:
    print("custom hash dict", str(error))
try:
    {HashRaisesTypeError()}
except TypeError as error:
    print("custom hash set", str(error))

# Even an empty container must validate the lookup key's hash.
try:
    [] in {}
except TypeError as error:
    print("empty dict membership", str(error))
try:
    [] in set()
except TypeError as error:
    print("empty set membership", str(error))

class EqBase:
    def __eq__(self, other):
        return True

class InheritsUnhashable(EqBase):
    pass

class RestoresHash(EqBase):
    def __hash__(self):
        return 17

try:
    hash(InheritsUnhashable())
except TypeError as error:
    print("inherited", str(error))
print("explicit hash", hash(RestoresHash()))

class HashBase:
    def __hash__(self):
        return 23

class EqBaseForMro:
    def __eq__(self, other):
        return True

class HashFirst(HashBase, EqBaseForMro):
    pass

class EqFirst(EqBaseForMro, HashBase):
    pass

print("mro hash first", hash(HashFirst()))
try:
    hash(EqFirst())
except TypeError as error:
    print("mro eq first", str(error))

class NegativeHash:
    def __hash__(self):
        return -1

print("negative hash normalized", hash(NegativeHash()))

class BadHash:
    def __hash__(self):
        return 1.5

try:
    hash(BadHash())
except TypeError as error:
    print("bad hash result", str(error))

class EqOverridesHash(HashBase):
    def __eq__(self, other):
        return True

try:
    hash(EqOverridesHash())
except TypeError as error:
    print("override", str(error))

class ExplicitNone:
    __hash__ = None
    def __eq__(self, other):
        return True

try:
    hash(ExplicitNone())
except TypeError as error:
    print("explicit None", str(error))
