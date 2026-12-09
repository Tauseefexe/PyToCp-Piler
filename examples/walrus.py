if (n := 10) > 5:
    print("big", n)

total = 0
i = 0
while (i := i + 1) <= 5:
    total += i
print(total)

results = []
for x in range(5):
    if (y := x * x) > 3:
        results.append(y)
print(results)


def compute():
    print("computing")
    return 42


if (z := compute()) == 42:
    print("got", z)

a = (b := 5) + (c := 10)
print(a, b, c)

n2 = 0
while True:
    n2 += 1
    if n2 >= 3:
        break
print(n2)

words = "hello world foo"
w = words.split()
count = 0
idx = 0
while idx < len(w) and (word := w[idx]):
    count += 1
    idx += 1
print(count)

data = [3, 7, 2, 9, 4]
m = data[0]
for v in data:
    if (m := v if v > m else m) == v:
        pass
print(m)
