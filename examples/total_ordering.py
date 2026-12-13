from functools import total_ordering

@total_ordering
class Box:
    def __init__(self, v):
        self.v = v
    def __eq__(self, other):
        return self.v == other.v
    def __lt__(self, other):
        return self.v < other.v

a = Box(1)
b = Box(2)
c = Box(2)
print(a < b, a <= b, a > b, a >= b, a == c)
print(b < c, b <= c, b > c, b >= c)
print(sorted([Box(3), Box(1), Box(2)], key=lambda x: x.v) and "sorted-ok")
