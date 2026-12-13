class Vector:
    def __init__(self, x, y):
        self.x = x
        self.y = y

    def __add__(self, other):
        return Vector(self.x + other.x, self.y + other.y)

    def __sub__(self, other):
        return Vector(self.x - other.x, self.y - other.y)

    def __mul__(self, scalar):
        return Vector(self.x * scalar, self.y * scalar)

    def __rmul__(self, scalar):
        return Vector(self.x * scalar, self.y * scalar)

    def __eq__(self, other):
        return self.x == other.x and self.y == other.y

    def __hash__(self):
        return hash((self.x, self.y))

    def __lt__(self, other):
        return (self.x * self.x + self.y * self.y) < (other.x * other.x + other.y * other.y)

    def __len__(self):
        return int(self.x) + int(self.y)

    def __bool__(self):
        return self.x != 0 or self.y != 0

    def __str__(self):
        return f"Vector({self.x}, {self.y})"

    def __getitem__(self, idx):
        if idx == 0:
            return self.x
        if idx == 1:
            return self.y
        raise IndexError("Vector index out of range")

    def __setitem__(self, idx, value):
        if idx == 0:
            self.x = value
        elif idx == 1:
            self.y = value
        else:
            raise IndexError("Vector index out of range")

    def __contains__(self, value):
        return value == self.x or value == self.y

    def __matmul__(self, other):
        return self.x * other.x + self.y * other.y


v1 = Vector(1, 2)
v2 = Vector(3, 4)
print(v1 + v2)
print(v1 - v2)
print(v1 * 3)
print(3 * v1)
print(v1 == Vector(1, 2))
print(v1 == v2)
print(v1 < v2)
print(len(v1))
print(bool(v1))
print(bool(Vector(0, 0)))
print(v1[0], v1[1])
v1[0] = 99
print(v1[0])
print(3 in v2)
print(99 in v2)
print(v1 @ v2)
print([(w.x, w.y) for w in sorted([v2, Vector(1, 2)])])
s = {Vector(1, 2), Vector(1, 2), Vector(3, 4)}
print(len(s))


class Empty:
    def __bool__(self):
        return False


e = Empty()
print(bool(e))
if e:
    print("truthy")
else:
    print("falsy")


class Counter:
    def __init__(self, limit):
        self.i = 0
        self.limit = limit

    def __iter__(self):
        return self

    def __next__(self):
        if self.i >= self.limit:
            raise StopIteration
        val = self.i
        self.i += 1
        return val


c = Counter(5)
total = 0
for x in c:
    total += x
print(total)

print(list(Counter(4)))
print(sum(Counter(4)))

it = iter([10, 20, 30])
print(next(it))
print(next(it))
print(next(it))
print(next(it, "done"))

it2 = iter("ab")
print(next(it2))
print(next(it2))
try:
    next(it2)
except StopIteration:
    print("stopped")


class Adder:
    def __init__(self, n):
        self.n = n

    def __call__(self, x):
        return x + self.n


add5 = Adder(5)
print(add5(10))
print(callable(add5))
print(callable(42))
print(callable(Vector(1, 2)))


class Resource:
    def __enter__(self):
        print("enter")
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        print("exit", exc_val is not None)
        return False


with Resource() as r:
    print("inside")

try:
    with Resource() as r:
        raise ValueError("boom")
except ValueError as e:
    print("caught", e)
