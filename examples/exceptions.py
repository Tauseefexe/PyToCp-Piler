try:
    x = 1 / 0
except ZeroDivisionError as e:
    print("caught:", e)

try:
    d = {"a": 1}
    print(d["z"])
except KeyError as e:
    print("key error:", e)

def risky(n):
    if n == 0:
        raise ValueError("bad value")
    elif n == 1:
        raise TypeError("bad type")
    return n * 2

for n in [0, 1, 2]:
    try:
        print(risky(n))
    except (ValueError, TypeError) as e:
        print("handled:", type(e), str(e))

def f(n):
    try:
        if n < 0:
            raise ValueError("negative")
        result = n * 2
    except ValueError as e:
        print("error:", e)
        return -1
    else:
        print("no error, result =", result)
    finally:
        print("cleanup for", n)
    return result

print(f(5))
print(f(-5))

try:
    x = 1/0
except:
    print("bare except caught")

def g():
    try:
        raise ValueError("inner")
    except ValueError:
        raise

try:
    g()
except ValueError as e:
    print("re-raised:", e)

print(isinstance(5, int))
print(isinstance(5, (int, float)))
print(isinstance(True, int))
print(isinstance(5, bool))
print(isinstance("hi", str))
print(type(5))
print(type("hi"))
print(type(3.14))
a = [1,2,3]
b = a
print(id(a) == id(b))
print(id(a) == id([1,2,3]))

print("%d apples" % 5)
print("%s and %s" % ("a", "b"))
print("%.2f" % 3.14159)
print("%5d|" % 3)
print("%-5d|" % 3)

print("{} and {}".format("x", "y"))
print("{0} {1} {0}".format("a", "b"))
print("{name} is {age}".format(name="bob", age=5))
print("{:.2f}".format(3.14159))

def h():
    try:
        return 1
    finally:
        print("h finally")
print(h())
