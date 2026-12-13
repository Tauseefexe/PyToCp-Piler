class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

p = Point(1, 2)
print(getattr(p, "x"))
print(getattr(p, "z", "default"))
setattr(p, "z", 99)
print(p.z)
print(hasattr(p, "x"))
print(hasattr(p, "nope"))
delattr(p, "z")
print(hasattr(p, "z"))
print(sorted(vars(p).items()))
print(format(3.14159, ".2f"))
print(format(42, "05d"))
print(format("hi"))
