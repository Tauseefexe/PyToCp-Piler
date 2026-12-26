# Plain module-level function defaults are evaluated at the def statement,
# once, and retained as shared objects when a call omits the parameter.
calls = 0
global_value = 10
events = []

def make_list():
    global calls
    calls += 1
    events.append((calls, global_value))
    return [global_value]

def use(items=make_list()):
    items.append(len(items))
    print("items", items)

global_value = 20
print("definition", calls, events)
use()
use()
use([7])
print("after", calls, events)

# A scalar default freezes the value visible at definition time.
def scalar(value=global_value):
    print("scalar", value)

global_value = 30
scalar()
scalar(global_value)

# Multiple defaults are evaluated exactly once, left-to-right.
order = []
def mark(value):
    order.append(value)
    return value

def pair(first=mark("first"), second=mark("second")):
    print("pair", first, second)

print("order", order)
pair()
pair(second="override")
