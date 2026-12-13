def f(a, *, b=10, **rest):
    return a, b, rest

print(f(1))
print(f(1, b=20))
print(f(1, c=3, d=4))
print(f(1, b=99, c=3))

def g(a, b=2, *args, c, d=40, **kw):
    return a, b, args, c, d, kw

print(g(1, c=5))
print(g(1, 2, 3, 4, c=5, d=6, e=7))

def rec(n, acc=0):
    if n == 0:
        return acc
    return rec(n-1, acc+n)
print(rec(5))

try:
    print(f())
except TypeError as e:
    print("err:", e)

def h(*, a, b):
    return a+b
try:
    print(h(1, 2))
except TypeError as e:
    print("err2:", e)

def f2(a, b, /, c, *, d):
    return a + b + c + d
print(f2(1, 2, 3, d=4))
try:
    f2(a=1, b=2, c=3, d=4)
except TypeError as e:
    print("TypeError:", e)
try:
    f2(1, 2, 3, 4)
except TypeError as e:
    print("TypeError:", e)

def f3(a, b):
    return a + b
try:
    f3(1, 2, 3)
except TypeError as e:
    print("TypeError:", e)
try:
    f3(1, b=2, c=3)
except TypeError as e:
    print("TypeError:", e)
try:
    f3(1, 2, a=5)
except TypeError as e:
    print("TypeError:", e)
