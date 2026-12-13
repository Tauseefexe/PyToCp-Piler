# mastertest.py - every example/test in examples/ merged into one program.
#
# This is a convenience file: running it (through PyToCp-Piler, or
# through real CPython) exercises everything the engine supports in one
# shot - literals/arithmetic, variables & dynamic retyping, if/elif/else,
# while/for loops + break/continue, full function semantics (defaults,
# *args, **kwargs, recursion, nested closures), the whole-program fast-path
# specialization, list/tuple/set/dict + their methods, f-strings, is/in,
# float formatting edge cases, and print()'s sep/end/file/flush kwargs.
#
# Each section below is the untouched logic of one file from examples/,
# just with its top-level variable names prefixed per-section (sNN_) so two
# unrelated sections never shadow each other's names - the printed output
# of every section is therefore identical to running that example alone.
#
# NOTE: this file intentionally does NOT start with "import sys", because
# PyToCp-Piler recognizes sys.stdout/sys.stderr as a built-in print()
# destination without needing an import - but real CPython does need the
# import to run the stderr section near the bottom. To diff this file's
# output against real CPython, prepend "import sys" first, e.g.:
#   { echo "import sys"; cat mastertest.py; } > /tmp/mastertest.ref.py
#   python3 /tmp/mastertest.ref.py

# ===================================================================
# 1. basics.py - print() fundamentals
# ===================================================================
print("Hello, World!")
print("PyToCp-Piler")
print(1, 2, 3)
print(1, 2, 3, sep=", ")
print("no newline", end="")
print(" - continued")
print()
print("a", "b", "c", sep="-", end="!\n")

# ===================================================================
# 2. variables.py - variables, type hints, dynamic values
# ===================================================================
s2_name = "Max"
s2_age = 7
s2_pi = 3.14159
s2_is_cool = True
s2_nothing = None
s2_numbers = [1, 2, 3, 4, 5]
s2_words = ["alpha", "beta", "gamma"]

print(s2_name)
print(s2_age)
print(s2_pi)
print(s2_is_cool)
print(s2_nothing)
print(s2_numbers)
print(s2_words)

s2_greeting = "Hello, " + s2_name + "!"
print(s2_greeting)

s2_total = 0
s2_total = s2_total + s2_age
s2_total = s2_total + 10
print(s2_total)

s2_half = s2_age / 2
print(s2_half)

s2_combined = s2_numbers + [6, 7]
print(s2_combined)

s2_repeated = "ab" * 3
print(s2_repeated)

s2_x: int = 100
s2_y: float = 2.5
s2_z: list[int] = []
print(s2_x, s2_y, s2_z)

# ===================================================================
# 3. numbers.py - arithmetic & float formatting
# ===================================================================
print(1 + 2)
print(10 - 3)
print(4 * 5)
print(7 / 2)
print(7 // 2)
print(-7 // 2)
print(7 % 3)
print(-7 % 3)
print(7 % -3)
print(2 ** 10)
print(2 ** -1)
print(-2 ** 2)
print(2.5 + 1)
print(1.0)
print(100.0)
print(0.1)
print(1e20)
print(1e-20)
print(1.5e16)
print(123456789012345.0)
print(0.0001)
print(0.00001)
print(-0.0)
print(3.14159265358979)
print(1 / 3)

# ===================================================================
# 4. aug_assign.py - augmented assignment operators
# ===================================================================
s4_x = 10
s4_x += 5
print(s4_x)
s4_x -= 3
print(s4_x)
s4_x *= 2
print(s4_x)
s4_x //= 4
print(s4_x)
s4_x %= 4
print(s4_x)
s4_x **= 3
print(s4_x)

s4_y = 10.0
s4_y += 2.5
print(s4_y)
s4_y /= 4
print(s4_y)

s4_s = "ab"
s4_s += "cd"
print(s4_s)
s4_s *= 2
print(s4_s)

s4_lst = [1, 2]
s4_lst += [3, 4]
print(s4_lst)

# ===================================================================
# 5. if_elif_else.py - branching & truthiness
# ===================================================================
s5_age = 20
if s5_age < 13:
    print("child")
elif s5_age < 20:
    print("teen")
elif s5_age < 65:
    print("adult")
else:
    print("senior")

s5_score = 85
if s5_score >= 90:
    s5_grade = "A"
elif s5_score >= 80:
    s5_grade = "B"
elif s5_score >= 70:
    s5_grade = "C"
else:
    s5_grade = "F"
print("grade:", s5_grade)

s5_x = 0
if s5_x:
    print("truthy int")
else:
    print("falsy int")

s5_s = ""
if s5_s:
    print("truthy str")
else:
    print("falsy str")

s5_lst = []
if s5_lst:
    print("truthy list")
else:
    print("falsy list")

s5_n = None
if s5_n == None:
    print("n is none-ish (fallback)")
elif not s5_n:
    print("n is falsy")
else:
    print("n is truthy")

if True and False:
    print("unreachable")
elif True or False:
    print("reachable via or")

# ===================================================================
# 6. dynamic_typing.py - a variable holding different types per branch
# ===================================================================
s6_flag = True
if s6_flag:
    s6_value = 42
else:
    s6_value = "fallback"
print(s6_value)

s6_mode = "strict"
if s6_mode == "strict":
    s6_result = 1.5
elif s6_mode == "loose":
    s6_result = "loose-mode"
else:
    s6_result = None
print(s6_result)

# ===================================================================
# 7. loops.py - for/while, break/continue
# ===================================================================
for s7_i in range(5):
    print("i =", s7_i)

s7_total = 0
for s7_i in range(1, 11):
    s7_total += s7_i
print("sum 1..10 =", s7_total)

s7_n = 0
while s7_n < 5:
    if s7_n == 2:
        s7_n += 1
        continue
    print("n =", s7_n)
    s7_n += 1
    if s7_n == 4:
        break

for s7_ch in "abc":
    print("char:", s7_ch)

for s7_x in [10, 20, 30]:
    print("x:", s7_x)

# ===================================================================
# 8. functions.py - defaults, *args, **kwargs, recursion, closures
# ===================================================================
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

for s8_i in range(8):
    print("fib", s8_i, "=", fib(s8_i))

def make_adder(amount):
    def add(x):
        return x + amount
    return add(10)

print(make_adder(5))

# ===================================================================
# 9. fastpath.py - whole-program native call-site specialization demo
# ===================================================================
def fib_fast(n):
    if n < 2:
        return n
    return fib_fast(n - 1) + fib_fast(n - 2)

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

for s9_i in range(15):
    print(fib_fast(s9_i))

s9_count = 0
for s9_n in range(2, 100):
    if is_prime(s9_n):
        s9_count += 1
print("primes below 100:", s9_count)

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

# ===================================================================
# 10. containers.py - list/tuple/set/dict methods
# ===================================================================
s10_nums = [5, 3, 9, 1]
s10_nums.append(7)
s10_nums.sort()
print(s10_nums)
print(s10_nums[0], s10_nums[-1], s10_nums[1:3])

s10_point = (3, 4)
print(s10_point, s10_point[0], s10_point[1])

s10_unique = {1, 2, 2, 3, 3, 3}
s10_unique.add(4)
print(sorted(s10_unique))

s10_ages = {"alice": 30, "bob": 25}
s10_ages["cara"] = 40
for s10_name, s10_age in s10_ages.items():
    print(s10_name, "is", s10_age)
print(s10_ages.get("dave", -1))

s10_letters = list("hello")
print(s10_letters)
print(len(s10_letters), len(s10_ages), len(s10_unique))

s10_words = "the quick brown fox".split(" ")
print(s10_words)
print(" ".join(s10_words))

# ===================================================================
# 11. fstrings_is_in.py - f-strings, is/in, identity vs equality
# ===================================================================
s11_name = "World"
s11_pi = 3.14159265
s11_count = 1234567

print(f"Hello, {s11_name}!")
print(f"Pi is about {s11_pi:.2f}")
print(f"Big number: {s11_count:,}")
print(f"{s11_name!r} has {len(s11_name)} letters")

s11_a = [1, 2, 3]
s11_b = s11_a
s11_c = [1, 2, 3]
print(s11_a is s11_b, s11_a is s11_c, s11_a == s11_c)

print(2 in s11_a, 9 in s11_a, "W" in s11_name, "z" in s11_name)
print(2 not in s11_a, "lo" in "hello")

s11_x = None
print(s11_x is None, s11_x is not None)

# ===================================================================
# 12. float_stress.py - float formatting edge cases
# ===================================================================
print(0.0)
print(-0.0)
print(1.0)
print(-1.0)
print(10.0)
print(100.0)
print(1000000.0)
print(10000000000000.0)
print(1e15)
print(1e16)
print(1e17)
print(9999999999999998.0)
print(1.1)
print(2.675)
print(0.1 + 0.2)
print(1.0 / 3.0)
print(2.0 / 3.0)
print(123.456)
print(-123.456)
print(1.23456789012345e+300)
print(1.23456789012345e-300)
print(5e-324)
print(1.7976931348623157e+308)
print(2.2250738585072014e-308)
print(100.5)
print(0.5)
print(0.25)
print(0.125)
print(3.0)
print(3.5)
print(123456789.123456)
print(1234567890123456.0)
print(12345678901234567.0)
print(1.0e100)
print(1.0e-100)
print(9.999999999999999)
print(10 / 4)
print(10 // 4)
print(-10 // 4)
print(10 % 4)
print(-10 % 4)
print(10 % -4)
print(2 ** 0.5)
print(4 ** 0.5)

# ===================================================================
# 13. mixed.py - grab-bag: truthiness, chained compares, stderr/flush
# ===================================================================
print(True, False, None)
print(not True, not 0, not "")
print(1 == 1.0, 1 == "1", "a" != "b")
print(1 < 2 < 3, 3 < 2 < 1, 1 < 2 > 0)
print([1, 2, 3])
print([1, "two", 3.0, True, None])
print([[1, 2], [3, 4]])
print([] == [])
print([1, 2] + [3, 4])
print([1, 2] * 3)
print("ab" * 3)
print(3 * "ab")
print("hello" + " " + "world")
print(1 and 2, 0 and 2, 1 or 2, 0 or 2)
print("quote: ", 'it\'s here', "with \"double\" quotes")
print("to stderr", file=sys.stderr)
print("flushed", flush=True)
