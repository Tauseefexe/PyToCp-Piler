# `itertools` module shim coverage - a real CPython differential test.
# See `builtinShimModuleSource`'s "itertools" entry in src/compiler/codegen.cpp:
# every member here is a plain Python generator function/class, which now
# compiles to a genuine lazy C++20 coroutine (see GenTask's doc comment
# in runtime/pyrt.hpp) - so `itertools.count()`/`cycle()`/`repeat()` are
# REAL infinite lazy iterators, not an approximation; `islice` over an
# infinite source genuinely terminates instead of hanging.
import itertools

print(list(itertools.islice(itertools.count(), 5)))
print(list(itertools.islice(itertools.count(10, 2), 5)))
print(list(itertools.islice(itertools.cycle([1,2,3]), 8)))
print(list(itertools.repeat(7, 3)))
print(list(itertools.chain([1,2],[3,4],[5])))
print(list(itertools.chain.from_iterable([[1,2],[3],[4,5]])))
print(list(itertools.islice(range(10), 2, 8, 2)))
print(list(itertools.compress('ABCDEF', [1,0,1,0,1,1])))
print(list(itertools.starmap(lambda x, y: x**y, [(2,5),(3,2)])))
print(list(itertools.accumulate([1,2,3,4,5])))
print(list(itertools.accumulate([1,2,3,4], initial=100)))
print(list(itertools.takewhile(lambda x: x<5, [1,3,5,7,2])))
print(list(itertools.dropwhile(lambda x: x<5, [1,3,5,7,2])))
print(list(itertools.filterfalse(lambda x: x%2==0, range(10))))
print(list(itertools.zip_longest([1,2,3],[1,2],fillvalue=0)))
print(list(itertools.product([1,2],[3,4])))
print(list(itertools.product([0,1], repeat=3)))
print(list(itertools.permutations([1,2,3])))
print(list(itertools.permutations([1,2,3], 2)))
print(list(itertools.combinations([1,2,3,4],2)))
print(list(itertools.combinations_with_replacement([1,2,3],2)))
print([(k, list(g)) for k, g in itertools.groupby([1,1,2,2,2,3,1,1])])
print(list(itertools.pairwise([1,2,3,4])))
print(list(itertools.batched('ABCDEFG', 3)))
