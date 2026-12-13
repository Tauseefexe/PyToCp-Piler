# Real __slots__ storage restriction: declared attribute names only,
# AttributeError (with CPython's exact wording) on anything else, no
# instance __dict__ at all for a fully slotted hierarchy, subclass
# without its own __slots__ regains a real __dict__, single-string form,
# and __dict__ aliasing/hasattr for an ordinary (non-slotted) class.

class Point:
    __slots__ = ('x', 'y')
    def __init__(self, x, y):
        self.x = x
        self.y = y
    def __repr__(self):
        return f"Point({self.x}, {self.y})"

p = Point(1, 2)
print(p)
print(hasattr(p, '__dict__'))

try:
    p.z = 99
except AttributeError as e:
    print(e)

del p.x
try:
    print(p.x)
except AttributeError as e:
    print(e)

try:
    del p.nope
except AttributeError as e:
    print(e)


class Empty:
    __slots__ = ()

e = Empty()
try:
    e.anything = 1
except AttributeError as ex:
    print(ex)


class Named:
    __slots__ = 'value'
    def __init__(self, v):
        self.value = v

n = Named(42)
print(n.value)
try:
    n.extra = 1
except AttributeError as ex:
    print(ex)


class Base:
    __slots__ = ('a',)

class Child(Base):
    pass

c = Child()
c.a = 1
c.b = 2  # Child has no own __slots__, so it (and Base-through-it) regains a real __dict__
print(c.a, c.b)
print(hasattr(c, '__dict__'))


class Plain:
    pass

pl = Plain()
pl.foo = 1
print(hasattr(pl, '__dict__'))
d = pl.__dict__
d['bar'] = 2
print(pl.bar)
pl.baz = 3
print(sorted(d.items()))
print(sorted(vars(pl).items()))


from dataclasses import dataclass

@dataclass(slots=True)
class SlottedPoint:
    x: int
    y: int

sp = SlottedPoint(5, 6)
print(sp.x, sp.y)
try:
    sp.z = 1
except AttributeError as ex:
    print(ex)
