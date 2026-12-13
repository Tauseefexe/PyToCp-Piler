# Calling a @staticmethod/an ordinary method THROUGH THE CLASS ITSELF
# (not an instance) - e.g. `ClassName.static_method(...)` or the
# "unbound method call" form `ClassName.method(an_instance, *rest)` - a
# real CPython differential test, and a regression test for a gap found
# while adding the `itertools` module shim (`itertools.chain.
# from_iterable(...)` needs exactly this calling shape). `@classmethod`
# accessed through the class itself is intentionally not exercised here
# byte-for-byte: this engine represents a classmethod's `cls` as a plain
# string holding the class name rather than a real class/type object (a
# disclosed narrowing - see DOCUMENTATION.md), so an equality/identity
# check against `cls` diverges from real CPython by construction and
# isn't a fair byte-for-byte comparison.

class Util:
    @staticmethod
    def add(a, b):
        return a + b

    def instance_method(self, x):
        return self.value + x

    def __init__(self, value):
        self.value = value


print(Util.add(2, 3))

u = Util(10)
print(Util.instance_method(u, 5))  # the "unbound method call" form
