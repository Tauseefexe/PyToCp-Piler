def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)

def is_prime(n):
    if n < 2:
        return False
    i = 2
    while i * i <= n:
        if n % i == 0:
            return False
        i += 1
    return True

def square_sum(a, b):
    return a * a + b * b

def bigint_successor(n):
    return n + 1

def add_one_boxed(n):
    value = n
    value += 1
    print("increment result:", value)
    return value > n

def increment_max_local(n):
    value = 2 ** 63 - 1
    value += 1
    print("increment max local:", value)
    return value > n

def decrement_min_local(n):
    value = -(2 ** 63)
    value += -1
    print("decrement min local:", value)
    return value < n

def product_le(a, b, limit):
    return a * b <= limit

def divisible(a, b):
    return a % b == 0

def range_sum(n):
    total = 0
    for i in range(n):
        total += i
    return total

def average(x, y, z):
    return (x + y + z) / 3.0

def poly(x):
    y = x * x + 2 * x + 1
    return y

for i in range(15):
    print(fib(i))

count = 0
for n in range(2, 100):
    if is_prime(n):
        count += 1
print("primes below 100:", count)

print(square_sum(3, 4))
print("bigint fast path:", bigint_successor(2 ** 100))
print("bigint overflow fallback:", bigint_successor(2 ** 63 - 1))
print("boxed increment:", add_one_boxed(41))
print("boxed increment overflow:", add_one_boxed(2 ** 63 - 1))
print("boxed local overflow:", increment_max_local(0))
print("boxed local underflow:", decrement_min_local(0))
print("fused product compare:", product_le(3, 4, 12))
print("fused BigInt product compare:", product_le(2 ** 32, 2 ** 32, 2 ** 64))
print("fused BigInt product compare false:", product_le(2 ** 32, 2 ** 32, 2 ** 64 - 1))
print("fused modulo zero:", divisible(-12, 6), divisible(-13, 6), divisible(2 ** 100, 16))
try:
    divisible(1, 0)
except ZeroDivisionError:
    print("fused modulo zero division preserved")
print("integer multiplication fallback:", square_sum(2 ** 32, 2 ** 32))
print("int64 range helper:", range_sum(10))
print("wide empty range fallback:", range_sum(-(2 ** 100)))
print(average(1.0, 2.0, 3.0))
print(poly(5))

# identity() is called with several different types at different call sites,
# so it must stay fully dynamic (no single native kind applies) and still
# produce correct results through the generic path.
def identity(v):
    return v

print(identity(5))
print(identity(5.5))
print(identity("hello"))
print(identity(True))
