# PyToCp-Piler-only sanity check for @classmethod (NOT a CPython differential test -
# see DOCUMENTATION.md section 8.11: `cls` is a plain string holding the
# runtime class's name, not a real class/type object, so this script's
# printed values intentionally do not match what CPython would print for
# the same source - it instead self-validates the documented, narrowed
# behavior: (1) `cls` resolves to the ACTUAL runtime class of the
# receiver (polymorphic dispatch, matching CPython's own classmethod
# binding-to-type(obj)-or-the-class-itself rule), not always the class
# the method was textually defined in.
class Counter:
    def __init__(self, n):
        self.n = n

    @classmethod
    def class_name(cls):
        return cls

    def value(self):
        return self.n


class SubCounter(Counter):
    pass


checks_passed = 0
checks_failed = 0


def check(label, actual, expected):
    global checks_passed, checks_failed
    if actual == expected:
        checks_passed = checks_passed + 1
        print("PASS", label)
    else:
        checks_failed = checks_failed + 1
        print("FAIL", label, "got", actual, "expected", expected)


c = Counter(5)
check("classmethod via base instance", c.class_name(), "Counter")

sc = SubCounter(7)
check("classmethod via subclass instance (polymorphic)", sc.class_name(), "SubCounter")

check("instance method still works alongside classmethod", c.value(), 5)
check("instance method still works alongside classmethod (sub)", sc.value(), 7)

print("checks_passed", checks_passed)
print("checks_failed", checks_failed)
