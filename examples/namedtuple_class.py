from typing import NamedTuple

class Point(NamedTuple):
    x: int
    y: int = 0

    def dist(self):
        return (self.x ** 2 + self.y ** 2) ** 0.5

p = Point(3, 4)
print(p)
print(p.x, p.y)
print(p.dist())
print(p._fields)
print(p._field_defaults)
print(p._asdict())
q = p._replace(x=10)
print(q)
print(list(p))
print(len(p))
print(p[0], p[1])
print(p == (3, 4))
r = Point._make([5, 6])
print(r)
match p:
    case Point(x=3, y=4):
        print("matched 3,4")
    case _:
        print("no match")
