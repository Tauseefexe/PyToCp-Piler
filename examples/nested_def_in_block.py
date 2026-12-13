# A `def` nested inside an `if`/`for`/`while` block - not directly inside
# a function, and not a direct top-level statement either - used to crash
# the generated C++ compiler the moment it was called (a real, previously
# undetected gap, now fixed). This file guards that fix as a regression
# test.

x = 5
if x > 0:
    def g():
        return 42
    print(g())

funcs = []
for i in range(3):
    def f(i=i):
        return i * i
    funcs.append(f)
print([fn() for fn in funcs])

n = 0
while n < 2:
    def h():
        return "from while"
    print(h())
    n += 1
