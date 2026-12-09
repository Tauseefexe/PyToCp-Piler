def logger(fn):
    def wrapper(*args, **kwargs):
        print("calling")
        result = fn(*args, **kwargs)
        print("done")
        return result
    return wrapper

@logger
def add(a, b):
    return a + b

print(add(2, 3))

def repeat(n):
    def deco(fn):
        def wrapper(*args, **kwargs):
            result = None
            for i in range(n):
                result = fn(*args, **kwargs)
            return result
        return wrapper
    return deco

@repeat(3)
def greet(name):
    print("hi", name)
    return name

greet("bob")

def f(a, b, /, c, *, d):
    return a + b + c + d
print(f(1, 2, 3, d=4))

def g(a, *, b=10):
    return a + b
print(g(5))
print(g(5, b=20))

def bold(fn):
    def wrapper(*a, **k):
        return "<b>" + fn(*a, **k) + "</b>"
    return wrapper

def italic(fn):
    def wrapper(*a, **k):
        return "<i>" + fn(*a, **k) + "</i>"
    return wrapper

@bold
@italic
def shout(name):
    return "hello " + name

print(shout("world"))

def caller():
    return shout("x")
print(caller())

def tracer(fn):
    def wrapper(*a, **k):
        return fn(*a, **k)
    return wrapper

@tracer
def fib(n):
    if n < 2:
        return n
    return fib(n-1) + fib(n-2)

print(fib(10))

counter = 0
def count_calls(fn):
    def wrapper(*a, **k):
        global counter
        counter += 1
        return fn(*a, **k)
    return wrapper

@count_calls
def ping():
    return "pong"

print(ping())
print(ping())
print(counter)

def wraps_kwargs(fn):
    def wrapper(*args, **kwargs):
        print("args:", args, "kwargs:", kwargs)
        return fn(*args, **kwargs)
    return wrapper

@wraps_kwargs
def greet2(name, greeting="hello"):
    return greeting + ", " + name

print(greet2("sam"))
print(greet2("sam", greeting="yo"))
print(greet2(name="sam2", greeting="hey"))

def make_adder(n):
    @wraps_kwargs
    def adder(x):
        return x + n
    return adder

a5 = make_adder(5)
print(a5(10))

flag = True
if flag:
    def branchfn():
        return "hi from if"
else:
    def branchfn():
        return "hi from else"

print(branchfn())

def outer2():
    return branchfn()
print(outer2())
