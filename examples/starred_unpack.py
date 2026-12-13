# Starred-unpack targets (`a, *b, c = [...]`) plus exact tuple-unpack,
# across plain assignment, nested patterns, and for-loop targets.

a, *b, c = [1, 2, 3, 4, 5]
print(a, b, c)

x, *y = [1, 2, 3]
print(x, y)

*p, q = [1, 2, 3]
print(p, q)

m, *n = [1]
print(m, n)

a2, (b2, *c2), d2 = [1, (2, 3, 4), 5]
print(a2, b2, c2, d2)

for first, *rest in [[1, 2, 3], [4, 5]]:
    print(first, rest)

# plain exact-count unpack still works correctly after the destructure
# rewrite that added length validation
i, j, k = [10, 20, 30]
print(i, j, k)

row1, row2 = [[1, 2], [3, 4]]
print(row1, row2)
