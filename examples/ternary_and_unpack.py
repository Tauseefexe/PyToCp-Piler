x = 5
y = "big" if x > 3 else "small"
print(y)

a = 10 if False else 20
print(a)

b = 1.5 if True else 2
print(b)


def classify(n):
    return "positive" if n > 0 else "negative" if n < 0 else "zero"


for v in [-5, 0, 5]:
    print(classify(v))

lst = [1, 2, 3]
print("empty" if not lst else "nonempty")


def side_effect():
    print("called")
    return 42


result = side_effect() if True else 999
print(result)
result2 = 999 if True else side_effect()
print(result2)

n = 7
print("even" if n % 2 == 0 else "odd")

total = 0
for i in range(10):
    total += i if i % 2 == 0 else -i
print(total)

a, (b, c) = (1, (2, 3))
print(a, b, c)

p, (q, (r, s)) = (1, (2, (3, 4)))
print(p, q, r, s)

data = [("alice", (90, 85)), ("bob", (70, 95))]
for pname, (math, sci) in data:
    print(pname, math, sci, math + sci)

m, n = 5, 10
print(m, n)

pairs = {"x": (1, 2), "y": (3, 4)}
for k, (v1, v2) in pairs.items():
    print(k, v1, v2)
