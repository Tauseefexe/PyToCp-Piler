# Parameter rebinding must use the generic pyrt::Val function, even when all
# external call sites pass the same float kind. A native double parameter
# cannot model rebinding to another Python type.
def assign_string(x):
    x = "rebound"
    print("assignment:", x)
    return 1.5


def walrus_string(x):
    print("walrus:", (x := "rebound"))
    return 2.5


def loop_target(x):
    for x in range(1):
        pass
    print("loop:", x)
    return 3.5


def comprehension_target(x):
    values = [x for x in range(2)]
    print("comprehension result:", values)
    return 4.5


def except_target(x):
    try:
        raise ValueError("caught")
    except ValueError as x:
        print("except:", x)
    return 5.5


def identity(value):
    return value


def keyword_fallback():
    result = identity(value="keyword")
    print("keyword fallback:", result)
    return 6.5


def generic_identity(value):
    return value


def conditional_fallback(flag):
    if flag:
        return generic_identity(value="keyword")
    return 7.5


def default_identity(value=1.75):
    return value


def default_fallback(flag):
    if flag:
        return default_identity()
    return "default-shape fallback"


def spread_fallback(flag):
    if flag:
        return generic_identity(*["spread-shape"])
    return 8.5


print(identity(1.25))
print(generic_identity(2.5))
print(conditional_fallback(True))
print(conditional_fallback(False))
print(default_identity(3.5))
print(default_fallback(True))
print(default_fallback(False))
print(spread_fallback(True))
print(spread_fallback(False))
print(keyword_fallback())
print(assign_string(10.0))
print(walrus_string(20.0))
print(loop_target(30.0))
print(comprehension_target(40.0))
print(except_target(50.0))
