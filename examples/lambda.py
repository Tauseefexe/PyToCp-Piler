# `lambda` expressions: first-class function values, closures, defaults,
# *args, recursion via a captured variable, and use as sorted()/min()/max()/
# list.sort()'s key= argument (including builtins used as a key function).

f = lambda x: x + 1
print(f(5))

add = lambda a, b: a + b
print(add(2, 3))

g = lambda x=10: x * 2
print(g(), g(5))

# lambdas as first-class values: stored in a list/dict, passed to a
# function, called back through a subscript expression
funcs = [lambda x: x + 1, lambda x: x * 2]
print([h(3) for h in funcs])

ops = {"add": lambda a, b: a + b, "sub": lambda a, b: a - b}
print(ops["add"](3, 4), ops["sub"](3, 4))

def apply(fn, val):
    return fn(val)
print(apply(lambda x: x * x, 6))

# closures: a lambda returned from a function keeps its captured variable
def make_adder(n):
    return lambda x: x + n
add5 = make_adder(5)
print(add5(10))

# recursion through a captured variable (CPython's own late-binding
# closure semantics - the lambda has no name of its own, but can still
# call itself through the outer variable it's assigned to)
fact = lambda n: 1 if n == 0 else n * fact(n - 1)
print(fact(5))

# a lambda returning another lambda
compose = lambda f, g: lambda x: f(g(x))
inc = lambda x: x + 1
dbl = lambda x: x * 2
print(compose(inc, dbl)(5))

# *args in a lambda
total = lambda *args: sum(args)
print(total(1, 2, 3, 4))

# key= argument: sorted()/.sort()/min()/max(), including a plain builtin
# name used as the key function
print(sorted([3, 1, 2], key=lambda x: -x))
words = ["bb", "a", "ccc"]
words.sort(key=len)
print(words)
print(min([3, -5, 2], key=abs))
print(max(["a", "bbb", "cc"], key=len))
