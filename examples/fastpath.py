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
