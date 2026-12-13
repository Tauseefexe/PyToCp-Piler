# A user-defined class whose __iter__ is itself written as a generator
# (yield-based) - a real CPython differential test, and a regression
# test for a subtle bug found while implementing true lazy generators
# (see GenTask's doc comment in runtime/pyrt.hpp): the generic
# __iter__/__next__ consumption paths (iterableToList, the for-loop's
# K::Object branch, and the list/set/dict-comprehension K::Object branch)
# must all accept __iter__ returning a true K::Iterator (a lazy
# generator), not just a plain K::Object implementing __next__ by hand.

class Range3:
    def __init__(self, n):
        self.n = n

    def __iter__(self):
        for i in range(self.n):
            yield i


class InfiniteFromClass:
    def __iter__(self):
        i = 0
        while True:
            yield i
            i += 1


r = Range3(4)
print(list(r))
for x in r:
    print(x)
print([x * x for x in Range3(5)])
print(sum(Range3(10)))

# A class-based infinite generator consumed via a for-loop that breaks
# early must terminate immediately (true laziness), not hang.
collected = []
for x in InfiniteFromClass():
    collected.append(x)
    if x >= 4:
        break
print(collected)

# ... and via a list/set comprehension's own K::Iterator-aware pull loop
# (bounded here by a plain `if`, which is NOT itself lazy, so this stays
# intentionally small - this just exercises that the comprehension's
# K::Object branch correctly obtains and drains the real __iter__
# generator rather than raising "object is not iterable").
print([x for x in Range3(6) if x % 2 == 0])
