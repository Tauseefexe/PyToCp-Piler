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

total = 0
for i in range(32):
    total += fib(i)
print("fib total:", total)

count = 0
for n in range(2, 2000000):
    if is_prime(n):
        count += 1
print("primes below 2,000,000:", count)
