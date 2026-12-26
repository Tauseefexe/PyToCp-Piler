# A plain module-level def is emitted as a static C++ function for calls,
# but its Python name still becomes bound only when execution reaches `def`.

def make_argument():
    print("argument evaluated")
    return 4


try:
    result = future_function(make_argument())
except NameError as error:
    print("early call:", type(error).__name__, str(error))

try:
    print(future_function)
except NameError as error:
    print("early value:", type(error).__name__, str(error))


def future_function(value):
    return value + 1


print("bound call:", future_function(5))
callable_value = future_function
print("function value:", callable_value(6))
