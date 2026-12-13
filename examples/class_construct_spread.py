class Point:
    def __init__(self, x, y, z=0):
        self.x = x
        self.y = y
        self.z = z
    def __repr__(self):
        return f"Point({self.x}, {self.y}, {self.z})"

coords = [1, 2, 3]
p = Point(*coords)
print(p)

kwargs = {"x": 10, "y": 20, "z": 30}
p2 = Point(**kwargs)
print(p2)

args2 = [5, 6]
kw2 = {"z": 99}
p3 = Point(*args2, **kw2)
print(p3)
