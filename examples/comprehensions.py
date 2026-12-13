xs = [1, 2, 3, 4, 5]

print([x * 2 for x in xs])
print([x for x in xs if x % 2 == 0])
print({x: x * x for x in xs})
print({x for x in xs if x > 2})
print(sum(x for x in xs))

d = {"a": 1, "b": 2, "c": 3}
print({k: v * 10 for k, v in d.items()})
print([k for k in d])

pairs = [(1, 2), (3, 4), (5, 6)]
print([a + b for a, b in pairs])

s = "hello world"
print([c.upper() for c in s if c != 'o'])

print([x for x in range(20) if x % 3 == 0 if x % 2 == 0])

matrix = [[1, 2, 3], [4, 5, 6]]
print([x for row in matrix for x in row])

print([[y for y in range(x)] for x in range(4)])


def make_squares(n):
    return [i * i for i in range(n)]
print(make_squares(5))


def outer():
    data = [10, 20, 30]
    def inner():
        return [x + 1 for x in data]
    return inner()
print(outer())

g = (x * x for x in range(5))
print(list(g))
print(tuple(x for x in range(4)))

big = sum(i * i for i in range(1000000))
print(big)
