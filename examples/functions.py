def square(x):
    return x * x

print(square(7))

def greet(name, greeting="Hello"):
    return greeting + ", " + name + "!"

print(greet("Ada"))
print(greet("Lin", greeting="Hi"))

def add_all(*nums):
    total = 0
    for n in nums:
        total += n
    return total

print(add_all(1, 2, 3, 4, 5))

def describe(**info):
    return info.get("name", "?") + " is " + str(info.get("age", 0))

print(describe(name="Sam", age=30))

def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)

for i in range(8):
    print("fib", i, "=", fib(i))

def make_adder(amount):
    def add(x):
        return x + amount
    return add(10)

print(make_adder(5))
