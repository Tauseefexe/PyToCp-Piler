# Self-recursion, mutual recursion, and forward references among sibling
# nested functions, plus escaping closures (nonlocal counters and a list
# of per-iteration closures capturing a loop variable via a default arg).

def make_factorial():
    def fact(n):
        if n <= 1:
            return 1
        return n * fact(n - 1)
    return fact

print(make_factorial()(5))

def parity_check():
    # is_even is defined BEFORE is_odd but calls it (forward reference to
    # a sibling nested def physically written later in the same body).
    def is_even(n):
        if n == 0:
            return True
        return is_odd(n - 1)
    def is_odd(n):
        if n == 0:
            return False
        return is_even(n - 1)
    return is_even(10), is_odd(10), is_even(7), is_odd(7)

print(parity_check())

def make_counter():
    count = 0
    def increment():
        nonlocal count
        count += 1
        return count
    return increment

c1 = make_counter()
c2 = make_counter()
print(c1(), c1(), c1())
print(c2())

def make_adders():
    adders = []
    for i in range(3):
        def adder(x, i=i):
            return x + i
        adders.append(adder)
    return adders

fns = make_adders()
print([f(10) for f in fns])

# A dispatcher calling several helper siblings declared after it, nested
# directly (straight-line) in the enclosing function's body - the same
# shape json.loads's parse_value/parse_string/parse_number/... use.
def run_dispatch(kind, value):
    def dispatch(k, v):
        if k == "double":
            return handle_double(v)
        elif k == "square":
            return handle_square(v)
        else:
            return handle_default(v)
    def handle_double(v):
        return v * 2
    def handle_square(v):
        return v * v
    def handle_default(v):
        return v
    return dispatch(kind, value)

print(run_dispatch("double", 7))
print(run_dispatch("square", 7))
print(run_dispatch("other", 7))
