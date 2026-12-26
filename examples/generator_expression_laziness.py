# Synchronous generator expressions are lazy, one-shot iterators.


events = []


def source():
    events.append("source")
    return [1, 2, 3]


def transform(value):
    events.append(value)
    return value * 10


g = (transform(value) for value in source())
print(type(g).__name__)
print(events)  # the outer iterable is evaluated when the expression is created
print(next(g))
print(events)  # element work is deferred until a pull
print(next(g))
print(events)
print(list(g))
print(events)
print(sum(value for value in [1, 2, 3]))

# The outer iterator is acquired at creation, so a non-iterable raises now,
# not on the first next().
try:
    invalid = (value for value in 1)
except TypeError as error:
    print("outer iterable error", str(error))


class OneShot:
    def __init__(self, values):
        self.values = values
        self.iter_calls = 0

    def __iter__(self):
        self.iter_calls += 1
        return iter(self.values)


one_shot = OneShot([4, 5])
one_shot_gen = (value for value in one_shot)
print(one_shot.iter_calls)  # CPython calls __iter__ once, at genexp creation
print(list(one_shot_gen))
print(one_shot.iter_calls)


# Each clause/filter runs only as demanded; an unbounded source stays usable
# when the consumer requests a finite prefix.
import itertools

infinite = (value for value in itertools.count())
print([next(infinite) for _ in range(4)])

pairs = (left * 10 + right for left in [1, 2] for right in [3, 4] if right == 4)
print(list(pairs))

# A nested genexp created by a later clause sees the enclosing target.
nested = (outer + inner for outer in [1, 2] for inner in (inner + outer for inner in [10, 20]))
print(list(nested))

# Inner generators retain the outer genexp's shared target cell. Advancing the
# outer generator changes what both deferred inner generators observe.
def nested_target_cell():
    outer = ((captured for _ in [0]) for captured in [1, 2])
    first = next(outer)
    second = next(outer)
    return first, second


first_inner, second_inner = nested_target_cell()
print(list(first_inner), list(second_inner))

# A target name also used by the outermost iterable resolves to the enclosing
# binding while constructing the generator, then to its own target in-body.
outer_values = [10, 20]
same_name = (outer_values for outer_values in outer_values)
print(list(same_name), outer_values)


def same_name_local():
    values = [30, 40]
    generator = (values for values in values)
    return list(generator), values


print(same_name_local())

# Lambdas created by the generator body close over its target cell; defaults
# are still frozen at each element's evaluation point.
late_functions = list((lambda: value) for value in [1, 2])
frozen_functions = list((lambda value=value: value) for value in [3, 4])
print([function() for function in late_functions])
print([function() for function in frozen_functions])

# Assignment expressions in a genexp body bind outside the implicit target
# scope and only run when the generator is advanced.
last_seen = None
walrus_values = (last_seen := value for value in [7, 8])
print(last_seen)
print(next(walrus_values), last_seen)
print(next(walrus_values), last_seen)

# Walrus targets in genexp bodies bind to their declared global/nonlocal
# scopes, and those writes are still deferred until the generator advances.
global_seen = 0


def update_global_lazily():
    global global_seen
    return (global_seen := value for value in [13, 14])


global_values = update_global_lazily()
print(global_seen)
print(next(global_values), global_seen)
print(next(global_values), global_seen)


def make_nonlocal_updater():
    value = 0

    def update():
        nonlocal value
        return (value := item for item in [5, 6])

    return update, lambda: value


update_nonlocal, read_nonlocal = make_nonlocal_updater()
nonlocal_values = update_nonlocal()
print(read_nonlocal())
print(next(nonlocal_values), read_nonlocal())
print(next(nonlocal_values), read_nonlocal())

# PEP 798's starred result yields each expanded item without materializing
# the generator expression's whole result.
chunks = (*chunk for chunk in [[6, 7], [8]])
print(type(chunks).__name__)
print(next(chunks))
print(list(chunks))

# Generator-expression targets have their own scope and do not overwrite an
# existing binding in the containing function/module.
item = 99
target_scope = (item for item in [1, 2])
print(item)
print(list(target_scope))
print(item)


def delayed_capture():
    current = 1
    values = (current for _ in [0])
    current = 2
    return values


print(next(delayed_capture()))
