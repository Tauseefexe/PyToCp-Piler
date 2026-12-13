class A:
    def greet(self):
        return "A"
    def who(self):
        return "A.who"

class B(A):
    def greet(self):
        return "B->" + super().greet()

class C(A):
    def greet(self):
        return "C->" + super().greet()
    def who(self):
        return "C.who"

class D(B, C):
    def greet(self):
        return "D->" + super().greet()

d = D()
print(d.greet())
print(d.who())
print(isinstance(d, A))
print(isinstance(d, B))
print(isinstance(d, C))
print(issubclass(D, A))
print(issubclass(D, C))


class Base:
    def ident(self):
        return "Base"


class Mixin1:
    def feature1(self):
        return "feature1"


class Mixin2:
    def feature2(self):
        return "feature2"


class Combined(Base, Mixin1, Mixin2):
    pass


combined = Combined()
print(combined.ident(), combined.feature1(), combined.feature2())


class ExplicitSuper(B):
    def greet(self):
        return "ExplicitSuper->" + super(ExplicitSuper, self).greet()


es = ExplicitSuper()
print(es.greet())


class Counter:
    def __init__(self):
        self._x = 0

    @property
    def x(self):
        return self._x

    @x.setter
    def x(self, value):
        if value < 0:
            raise ValueError("no negative")
        self._x = value


c = Counter()
print(c.x)
c.x = 5
print(c.x)
try:
    c.x = -1
except ValueError as e:
    print("caught", e)


class ReadOnly:
    @property
    def value(self):
        return 42


ro = ReadOnly()
print(ro.value)
try:
    ro.value = 1
except AttributeError as e:
    print("caught", e)
