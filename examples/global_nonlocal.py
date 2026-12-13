x = 5
def f():
    global x
    x = 10
f()
print(x)

def g():
    global y
    y = 100
g()
print(y)

def outer():
    count = 0
    def inner():
        nonlocal count
        count += 1
        return count
    print(inner())
    print(inner())
    print(count)
outer()

def outer2():
    total = 0
    def add(n):
        nonlocal total
        total = total + n
    for i in range(5):
        add(i)
    return total
print(outer2())

counter = 0
def incr():
    global counter
    counter += 1
incr()
incr()
incr()
print(counter)

