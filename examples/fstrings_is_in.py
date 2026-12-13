name = "World"
pi = 3.14159265
count = 1234567

print(f"Hello, {name}!")
print(f"Pi is about {pi:.2f}")
print(f"Big number: {count:,}")
print(f"{name!r} has {len(name)} letters")

a = [1, 2, 3]
b = a
c = [1, 2, 3]
print(a is b, a is c, a == c)

print(2 in a, 9 in a, "W" in name, "z" in name)
print(2 not in a, "lo" in "hello")

x = None
print(x is None, x is not None)
