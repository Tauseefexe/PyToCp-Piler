x = 10
x += 5
print(x)
x -= 3
print(x)
x *= 2
print(x)
x //= 4
print(x)
x %= 4
print(x)
x **= 3
print(x)

y = 10.0
y += 2.5
print(y)
y /= 4
print(y)

s = "ab"
s += "cd"
print(s)
s *= 2
print(s)

lst = [1, 2]
lst += [3, 4]
print(lst)

# Augmented slice assignment reads the slice first, evaluates the RHS,
# then stores the result back; list += accepts any iterable.
slice_values = [1, 2, 3]
slice_values[1:2] += (8, 9)
print(slice_values)
slice_values[1:1] += (7,)
print(slice_values)

# A non-unit-step slice cannot change length, so augmented extension raises
# the same extended-slice ValueError as CPython.
try:
    slice_values[::2] += [10]
except ValueError as e:
    print(type(e).__name__, str(e))
print(slice_values)

# Target container and bounds are evaluated before the right-hand side.
evaluation_order = []
target_values = [0, 1, 2]
def target_container():
    evaluation_order.append("container")
    return target_values
def lower_bound():
    evaluation_order.append("start")
    return 1
def upper_bound():
    evaluation_order.append("stop")
    return 2
def rhs_values():
    evaluation_order.append("rhs")
    return (9,)
target_container()[lower_bound():upper_bound()] += rhs_values()
print(evaluation_order)
print(target_values)
