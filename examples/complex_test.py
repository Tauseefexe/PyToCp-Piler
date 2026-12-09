a = 3 + 4j
b = 1 + 2j
print(a)
print(repr(a))
print(type(a))

print(4j)
print(-4j)
print(4J)
print(0j)
print(1j)
print(-1j)
print(3.5+2.5j)
print(-3.5-2.5j)
print(3+0j)
print(-3+0j)
print(0+3j)
print(0-3j)

print(a + b)
print(a - b)
print(a * b)
print(a / b)
print(a == b)
print(a == 3 + 4j)
print(a != b)
print(3 + 0j == 3)
print(3 + 0j == 3.0)
print(3 == 3 + 0j)
print(3 + 1j == 3)

print(a.real)
print(a.imag)
print(type(a.real))
print((3).real)
print((3).imag)
print((3.5).real)
print((3.5).imag)

print(a.conjugate())
print((1-2j).conjugate())

print(abs(3+4j))
print(abs(0j))
print(abs(-3-4j))

print(-a)
print(+a)
print(bool(0j))
print(bool(1j))
print(bool(0+0j))

print(a ** 2)
print(a ** 3)
print(a ** -1)
print(a ** 0)
print((1+1j) ** 0.5)
print((1+1j) ** (2+1j))
print((2+0j) ** 10)
try:
    print((0+0j) ** -1)
except ZeroDivisionError as e:
    print("ZeroDivisionError:", e)
try:
    print((0+0j) ** (1+1j))
except ZeroDivisionError as e:
    print("ZeroDivisionError:", e)
try:
    print(1 / (0j))
except ZeroDivisionError as e:
    print("ZeroDivisionError:", e)

print(1 + 2j)
print(2j + 1)
print(2 * (1+1j))
print((1+1j) * 2)
print(1.5 + 2j)
print(2j + 1.5)
print(2j * 1.5)

try:
    print(3j < 4j)
except TypeError as e:
    print("TypeError:", e)
try:
    print(3j < 4)
except TypeError as e:
    print("TypeError:", e)

print(isinstance(3+4j, complex))
print(isinstance(3, complex))

print(complex())
print(complex(3))
print(complex(3.5))
print(complex(3, 4))
print(complex(3.5, -2.5))
print(complex(1+2j))
print(complex(1+2j, 3))
print(complex(1, 2+3j))
print(complex("3+4j"))
print(complex("-3-4j"))
print(complex("4j"))
print(complex("-4j"))
print(complex("3"))
print(complex(" 3+4j "))
print(complex("(3+4j)"))
print(complex("j"))
print(complex("-j"))
try:
    print(complex("3 + 4j"))
except ValueError as e:
    print("ValueError:", e)
try:
    print(complex(""))
except ValueError as e:
    print("ValueError:", e)

try:
    print(int(3+4j))
except TypeError as e:
    print("TypeError:", e)
try:
    print(float(3+4j))
except TypeError as e:
    print("TypeError:", e)

print(str(3+4j))
print(f"{a}")
print([3+4j, 1+2j])
print((3+4j,))
d = {3+4j: "x"}
print(d[3+4j])

try:
    print((3+4j) // 2)
except TypeError as e:
    print("TypeError:", e)
try:
    print((3+4j) % 2)
except TypeError as e:
    print("TypeError:", e)

print(hash(3+4j) == hash(3+4j))
print(hash(3+0j) == hash(3))
