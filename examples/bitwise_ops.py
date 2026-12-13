a = 6
b = 3

print(a & b)
print(a | b)
print(a ^ b)
print(~a)
print(a << 2)
print(a >> 1)
print(-8 >> 1)

print(True & False)
print(True | False)
print(True ^ True)
print(~True, ~False)

x = 10
x &= 6
print(x)
x = 10
x |= 5
print(x)
x = 10
x ^= 3
print(x)
x = 10
x <<= 2
print(x)
x = 10
x >>= 1
print(x)

print(0xFF, 0o17, 0b1010, 0xff_ff)

def mask_byte(n):
    return n & 0xFF
print(mask_byte(300), mask_byte(100))

flags = 0
flags |= 1
flags |= 4
print(flags)
print(bool(flags & 1), bool(flags & 2))

print(1 << 2 + 3)
print(6 | 3 & 1)
