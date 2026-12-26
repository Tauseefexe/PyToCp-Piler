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

# A declaration in a nested suite applies to the complete containing scope.
branch_left = 0
branch_right = 0
def assign_branch_globals():
    if True:
        global branch_left, branch_right
    branch_left = 11
    branch_right = 12
assign_branch_globals()
print(branch_left)
print(branch_right)

# Cross-scope global writes keep the module value dynamically typed.
cross_scope_value = 1
def rebind_cross_scope_value():
    global cross_scope_value
    cross_scope_value = "global changed type"
rebind_cross_scope_value()
print(cross_scope_value)

# Class-suite global stores remain in the class body's source order and do
# not become class attributes themselves.
class ClassGlobalStore:
    global class_global_value
    before = 10
    class_global_value = before + 5
    after = class_global_value + 1
print(class_global_value)
print(ClassGlobalStore.before)
print(ClassGlobalStore.after)

# An annotation-only enclosing binding can be initialized through a
# multi-level nonlocal closure; the bound state is shared with the cell.
def annotated_nonlocal_cell():
    deferred: int
    def middle():
        def populate():
            if True:
                nonlocal deferred
            deferred = 23
        populate()
    middle()
    print(deferred)
annotated_nonlocal_cell()

# Deleting through a nonlocal declaration clears the shared bound state.
def delete_nonlocal_cell():
    cell = 31
    def remove():
        nonlocal cell
        del cell
    remove()
    try:
        print(cell)
    except UnboundLocalError:
        print("deleted nonlocal cell")
delete_nonlocal_cell()

