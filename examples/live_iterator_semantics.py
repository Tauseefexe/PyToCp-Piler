# Regression coverage for pull-based custom iterators and live built-in
# container iterators, compared against the selected CPython oracle.

class Values:
    def __init__(self, values):
        self.values = values
        self.index = 0
        self.calls = 0
    def __iter__(self):
        return self
    def __next__(self):
        self.calls += 1
        if self.index >= len(self.values):
            raise StopIteration
        value = self.values[self.index]
        self.index += 1
        return value

# Short-circuiting consumers must pull only as much as they need.
source = Values([1, 2, 3])
print("any", any(source), source.calls)
source = Values([0, 1, 2])
print("all", all(source), source.calls)
source = Values([7, 8, 9])
print("contains", 7 in source, source.calls)

# Fixed-arity unpacking only asks for one extra value to detect overflow;
# it must not drain an infinite/long custom iterator.
source = Values([1, 2, 3, 4, 5])
try:
    first, second = source
except ValueError as error:
    print("unpack", str(error), source.calls)

# `yield from` delegates lazily to a hand-written iterator too.
source = Values([10, 20, 30])
def relay():
    yield from source
stream = relay()
print("yield from", next(stream), source.calls)
print("yield from", next(stream), source.calls)

# `for` plus break must not pre-drain a custom iterator.
source = Values([4, 5, 6])
for value in source:
    print("break", value, source.calls)
    break

# Iterator-producing builtins stay lazy too, and the numeric consumers
# pull and process each item before requesting the next one.
source = Values([1, 2, 3])
mapped = map(lambda value: value * 10, source)
print("map lazy", type(mapped).__name__, source.calls, next(mapped), source.calls)
print("map rest", list(mapped), source.calls)
source1, source2 = Values([1, 2]), Values([10, 20, 30])
mapped = map(lambda left, right: left + right, source1, source2)
print("map multi lazy", source1.calls, source2.calls, next(mapped), list(mapped), source1.calls, source2.calls)
source = Values([0, 1, 2, 3])
filtered = filter(lambda value: value % 2, source)
print("filter lazy", type(filtered).__name__, source.calls, next(filtered), source.calls)
source = Values([7, 8])
enumerated = enumerate(source, start=10)
print("enumerate lazy", type(enumerated).__name__, source.calls, next(enumerated), source.calls)
source1, source2 = Values([1, 2, 3]), Values([10, 20])
zipped = zip(source1, source2)
print("zip lazy", type(zipped).__name__, source1.calls, source2.calls, next(zipped))
print("zip rest", list(zipped), source1.calls, source2.calls)
try:
    list(zip([1], [10, 20], strict=True))
except ValueError as error:
    print("zip strict", str(error))
source = Values([4, 2, 8])
print("sum pull", sum(source), source.calls)
source = Values([4, 2, 8])
print("sum start", sum(source, start=10), source.calls)
source = Values([4, 2, 8])
print("min pull", min(source), source.calls)
source = Values([4, 2, 8])
print("max pull", max(source), source.calls)
try:
    sum([1], 2, 3)
except TypeError as error:
    print("sum too many", str(error))
try:
    sum([1], extra=2)
except TypeError as error:
    print("sum unexpected keyword", str(error))
def sum_start_side_effect():
    print("sum argument evaluated")
    return 1
try:
    sum(start=sum_start_side_effect())
except TypeError as error:
    print("sum missing iterable", str(error))

source = Values([1, [], 3])
try:
    set(source)
except TypeError as error:
    print("set bad element", str(error), source.calls)

# Mutating materializers that consume live iterables in order.
expanded = []
def generated_lengths():
    yield len(expanded)
    yield len(expanded)
expanded.extend(generated_lengths())
print("extend live", expanded)
raw = bytearray()
def generated_bytearray_lengths():
    yield len(raw)
    yield len(raw)
raw.extend(generated_bytearray_lengths())
print("bytearray extend", list(raw))
try:
    raw.extend([10, 256])
except ValueError as error:
    print("bytearray invalid extend", str(error), list(raw))

byte_values = Values([65, 66])
print("bytes from iterator", list(bytes(byte_values)), byte_values.calls)
byte_values = Values([65, 256, 66])
try:
    bytes(byte_values)
except ValueError as error:
    print("bytes bad range", str(error), byte_values.calls)

pairs = Values([("a", 1), ("b", 2)])
print("dict from pairs", dict(pairs), pairs.calls)
updated = {"a": 0}
pairs = Values([("a", 3), ("c", 4)])
updated.update(pairs)
print("dict update pairs", updated, pairs.calls)
pairs = Values([("a", 1), ([], 2), ("c", 3)])
try:
    dict(pairs)
except TypeError as error:
    print("dict bad key", str(error), pairs.calls)
updated = {}
def generated_dict_pairs():
    yield len(updated), len(updated)
    yield len(updated), len(updated)
updated.update(generated_dict_pairs())
print("dict update live", updated)

set_target = set()
def generated_set_values():
    yield len(set_target)
    yield len(set_target)
set_target.update(generated_set_values())
print("set update live", sorted(set_target))

# A list iterator holds the actual list and observes appends/replacements.
items = [1, 2]
list_it = iter(items)
print("list first", next(list_it))
items.append(3)
items[1] = 20
print("list live", next(list_it), next(list_it, "end"), next(list_it, "end"))

items = [1, 2]
visited = []
for value in items:
    visited.append(value)
    if value == 2:
        items.append(3)
print("for list live", visited)

# List iteration is index-based: deletion before the current index shifts
# what the next call sees, matching CPython's list iterator.
items = [1, 2, 3]
list_it = iter(items)
print("delete first", next(list_it))
del items[1]
print("delete live", list(list_it))

# Once a list iterator has reported exhaustion, it stays exhausted even if
# the list is later extended.
items = []
list_it = iter(items)
print("empty", next(list_it, "end"))
items.append(9)
print("still exhausted", next(list_it, "end"))

# Bytearray iterators are also live; bytes, strings, and tuples are
# immutable and use the same pull interface without a mutation case.
raw = bytearray([65])
byte_it = iter(raw)
raw.append(66)
print("bytearray live", list(byte_it))
print("tuple iterator", list(iter((1, 2))))
print("string iterator", list(iter("ab")))
text = "aé🙂z"
print("unicode string", list(iter(text)), len(text), text[1], text[1:3], ord(text[2]))
print("reverse unicode", list(reversed(text)))
print("reverse bytes", list(reversed(bytes([65, 66, 67]))))
print("reverse tuple", type(reversed((1, 2))).__name__, list(reversed((1, 2))))

# Reverse iterators are real iterators and retain live mutable containers.
items = [1, 2, 3]
reverse_it = reversed(items)
print("reverse type", type(reverse_it).__name__, next(reverse_it))
items.append(4)
print("reverse live", list(reverse_it))
raw = bytearray([65, 66])
reverse_it = reversed(raw)
print("reverse bytearray", type(reverse_it).__name__, next(reverse_it))
raw.append(67)
print("reverse bytearray live", list(reverse_it))
mapping = {"a": 1, "b": 2}
print("reverse dict", type(reversed(mapping)).__name__, list(reversed(mapping)))
print("reverse dict views", list(reversed(mapping.keys())), list(reversed(mapping.values())), list(reversed(mapping.items())))

# Dict views remain live after creation; value updates are observed by a
# not-yet-advanced items iterator, while size changes raise RuntimeError.
mapping = {"a": 1, "b": 2}
items_view = mapping.items()
items_it = iter(items_view)
print("dict first", next(items_it))
mapping["b"] = 20
print("dict updated", next(items_it))
print("dict view", repr(items_view), len(items_view), ("b", 20) in items_view)
key_view = mapping.keys()
value_view = mapping.values()
print("other views", repr(key_view), repr(value_view), len(key_view), "a" in key_view, 20 in value_view)
print("view types", type(key_view).__name__, type(value_view).__name__, type(items_view).__name__)
print("view equality", key_view == {"a", "b"}, items_view == {("a", 1), ("b", 20)})
print("view operations", sorted(key_view & ["b", "c"]), sorted(key_view | {"c"}), key_view < {"a", "b", "c"})
print("items list membership", ["a", 1] in items_view, ("a", 1) in items_view)
try:
    hash(key_view)
except TypeError as error:
    print("view unhashable", str(error))

mapping = {"a": 1, "b": 2}
keys_it = iter(mapping)
first_key = next(keys_it)
del mapping["b"]
mapping["c"] = 3
print("dict same size", first_key, next(keys_it, "end"), next(keys_it, "end"))

mapping = {"a": 1}
keys_it = iter(mapping)
mapping["b"] = 2
try:
    next(keys_it)
except RuntimeError as error:
    print("dict resized", str(error))

mapping = {"a": 1}
try:
    for key in mapping:
        mapping["b"] = 2
except RuntimeError as error:
    print("dict loop resized", str(error))

# Set iterators reject a size change, as CPython does.
values = {1, 2}
set_it = iter(values)
values.add(3)
try:
    next(set_it)
except RuntimeError as error:
    print("set resized", str(error))

values = {1, 2}
try:
    for value in values:
        values.add(3)
except RuntimeError as error:
    print("set loop resized", str(error))

# A class that only implements __getitem__ still participates in CPython's
# legacy sequence-iterator fallback; invalid __iter__ returns are rejected.
class SequenceOnly:
    def __init__(self):
        self.calls = 0
    def __getitem__(self, index):
        self.calls += 1
        if index >= 3:
            raise IndexError
        return index * 2

sequence = SequenceOnly()
sequence_it = iter(sequence)
print("sequence fallback", type(sequence_it).__name__, next(sequence_it), sequence.calls, list(sequence_it), sequence.calls)

class InvalidIterator:
    def __iter__(self):
        return 42

try:
    iter(InvalidIterator())
except TypeError as error:
    print("invalid iterator", str(error))
