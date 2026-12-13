a, b = c, d = [1, 2]
print(a, b, c, d)

e, *f = g, h = (10, 20)
print(e, f, g, h)

x = y, z = (100, 200)
print(x, y, z)

p, q = r = [5, 6]
print(p, q, r)

m, (n, o) = x2, y2 = (1, (2, 3))
print(m, n, o, x2, y2)

(parent_a, parent_b), parent_c = ((7, 8), 9)
print(parent_a, parent_b, parent_c)


def outer():
    a2, b2 = c2, d2 = [1, 2]

    def inner():
        nonlocal c2, d2
        c2, d2 = 99, 100

    inner()
    return a2, b2, c2, d2


print(outer())
