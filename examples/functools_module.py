import functools
from functools import reduce, partial, wraps, lru_cache, cache

print(reduce(lambda a, b: a + b, [1, 2, 3, 4]))
print(reduce(lambda a, b: a + b, [1, 2, 3, 4], 100))
add5 = partial(lambda a, b: a + b, 5)
print(add5(10))

def greet(greeting, name):
    return f"{greeting} {name}"

hi = partial(greet, "hi")
print(hi("world"))

def deco(f):
    @wraps(f)
    def wrapper(*args, **kwargs):
        return f(*args, **kwargs)
    return wrapper

@deco
def greeter():
    """greets"""
    return "x"

print(greeter.__name__)
print(greeter.__doc__)

calls = []
@lru_cache(maxsize=2)
def square(x):
    calls.append(x)
    return x * x

print(square(5))
print(square(5))
print(len(calls))

@lru_cache
def cube(x):
    return x ** 3

print(cube(3))

@cache
def ident(x):
    return x

print(ident(5))
print(ident(5))
