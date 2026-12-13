# General descriptor protocol (PEP 252/PEP 487): `__get__`/`__set__`
# (data descriptors, which win over the instance `__dict__`), a plain
# `__get__`-only descriptor (non-data, loses to the instance `__dict__`),
# `__set_name__` (automatic name/owner binding at class-creation time),
# and accessing a descriptor through the class itself (`Config.VERSION`,
# which calls `__get__(None, owner)`) vs through an instance. A real
# CPython differential test (see runtime/pyrt.hpp's `getAttr`/`setAttr`/
# `maybeCallSetName` for the implementation).
class Positive:
    def __set_name__(self, owner, name):
        self.name = name
        self.private_name = "_" + name

    def __get__(self, obj, objtype=None):
        if obj is None:
            return self
        return getattr(obj, self.private_name, None)

    def __set__(self, obj, value):
        if value < 0:
            raise ValueError(f"{self.name} must be >= 0")
        setattr(obj, self.private_name, value)

class Product:
    price = Positive()
    quantity = Positive()

    def __init__(self, price, quantity):
        self.price = price
        self.quantity = quantity

    def total(self):
        return self.price * self.quantity

p = Product(10, 5)
print(p.total())
print(p.price, p.quantity)

p.price = 20
print(p.total())

try:
    p.price = -5
except ValueError as e:
    print("ValueError:", e)


class ReadOnly:
    def __init__(self, value):
        self.value = value
    def __get__(self, obj, objtype=None):
        return self.value

class Config:
    VERSION = ReadOnly("1.0")

print(Config.VERSION)
c = Config()
print(c.VERSION)
