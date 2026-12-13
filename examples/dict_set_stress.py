d = {}
for i in range(2000):
    d[i] = i * i
total = 0
for i in range(2000):
    total += d[i]
print(total)
print(len(d))
print(d[1999])

d2 = {"a": 1, "b": 2, "a": 3}
print(d2)

s = set()
for i in range(2000):
    s.add(i % 500)
print(len(s))
print(500 in s, 499 in s)

s2 = {1, 2, 3}
s3 = {2, 3, 4}
print(sorted(s2.union(s3)))
print(sorted(s2.intersection(s3)))
print(sorted(s2.difference(s3)))
print(s2 == {3, 2, 1})
print(s2 == s3)

s4 = {1, 2, 3}
s4.add(4)
s4.discard(2)
s4.remove(1)
print(sorted(s4))
s5 = s4.copy()
s5.add(99)
print(sorted(s4), sorted(s5))

lst = [5, 3, 9, 1, 4]
lst.sort(reverse=True)
print(lst)
print(sorted([3, 1, 2], reverse=True))
print(sorted(["banana", "apple", "cherry"], reverse=True))

d3 = {}
d3["k"] = "v"
d3.setdefault("k2", "v2")
print(d3.get("missing", "default"))
print(d3.pop("k"))
print(len(d3))
print(sorted(d3.keys()))
print(sorted(d3.values()))
for k, v in sorted(d3.items()):
    print(k, v)

d4 = {"x": 1}
d4.update({"y": 2, "z": 3})
print(sorted(d4.items()))
d5 = d4.copy()
d5["x"] = 999
print(d4["x"], d5["x"])
d4.clear()
print(len(d4), len(d5))

for key in sorted(d5):
    print(key)

big = {}
for i in range(50000):
    big[str(i)] = i
print(big["49999"], big["0"], len(big))

bigset = set()
for i in range(50000):
    bigset.add(i)
cnt = 0
for i in range(0, 50000, 7):
    if i in bigset:
        cnt += 1
print(cnt)
