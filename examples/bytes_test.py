a = b"hello"
b = b"hello"
c = b"world"
print(a)
print(repr(a))
print(a == b)
print(a == c)
print(a != c)
print(type(a))

d = bytearray(b"hello")
print(d)
print(repr(d))
print(type(d))
print(a == d)
print(d == a)

e = bytes()
print(e)
print(len(e))

f = bytes(5)
print(f)
print(len(f))

g = bytes([65, 66, 67, 0, 255])
print(g)
print(repr(g))

h = bytearray(5)
print(h)

i = bytearray([1, 2, 3])
print(i)

j = b"abc" + b"def"
print(j)
print(type(j))

k = bytearray(b"abc") + b"def"
print(k)
print(type(k))

l = b"abc" + bytearray(b"def")
print(l)
print(type(l))

m = b"ab" * 3
print(m)

n = 3 * b"xy"
print(n)

o = bytearray(b"z") * 3
print(o)

print(len(a))
print(a[0])
print(a[1])
print(a[-1])

p = bytearray(b"hello")
p[0] = 72
print(p)
try:
    p[0] = 300
except ValueError as e:
    print("ValueError:", e)

del p[0]
print(p)

print(a[1:3])
print(type(a[1:3]))
print(d[1:3])
print(type(d[1:3]))

print(104 in a)
try:
    print(999 in a)
except ValueError as e:
    print("ValueError:", e)
print(b"ell" in a)
print(b"xyz" in a)

for byte in b"AB":
    print(byte)

q = list(b"AB")
print(q)

print(bool(b""))
print(bool(b"x"))
print(bool(bytearray()))
print(bool(bytearray(b"x")))

s = "hello"
enc = s.encode()
print(enc)
print(type(enc))
dec = enc.decode()
print(dec)
print(type(dec))

print(b"hello".hex())
print(b"hello".count(b"l"))
print(b"hello".count(108))
print(b"hello".count(b""))
print(b"hello".count(b"l", 2, 5))
print(b"hello".find(b"l"))
print(b"hello".find(108))
print(b"hello".find(b"z"))
print(b"hello".rfind(b"l"))
print(b"hello".index(b"e"))
print(b"hello".rindex(b"l"))
print(b"hello".find(b"h", 2**100))
print(b"hello".find(b"ell", None, None))
print(b"hello".find(b"ell", 2, None))
print(b"hello".find(b"ell", None, 2))

class ByteNeedle:
    def __index__(self):
        return 108

print(b"hello".find(ByteNeedle()))
try:
    b"hello".find(2**100)
except ValueError as error:
    print("big byte", type(error).__name__, str(error))
try:
    b"hello".count([])
except TypeError as error:
    print("bad type", type(error).__name__, str(error))
try:
    b"hello".find(b"h", 1.5)
except TypeError as error:
    print("bad bound", type(error).__name__, str(error))

sep = b"-"
print(sep.join([b"a", b"b", b"c"]))

ba = bytearray(b"abc")
ba.append(100)
print(ba)
ba.extend(b"ef")
print(ba)
ba.insert(0, 90)
print(ba)
popped = ba.pop()
print(popped, ba)
ba.clear()
print(ba)
print(len(ba))

try:
    b"abc".append(1)
except AttributeError as e:
    print("AttributeError:", e)

s1 = {b"a", b"b"}
print(len(s1))
d1 = {b"key": 1}
print(d1[b"key"])

print(hash(b"abc") == hash(b"abc"))

print(sorted([b"c", b"a", b"b"]))
print(b"abc" < b"abd")
print(b"abc" < bytearray(b"abd"))
