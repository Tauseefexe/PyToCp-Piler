# CPython 3.15 / PEP 798: iterable and mapping unpacking in comprehensions.
# This fixture is intentionally prefixed python315_ so the differential
# runner can skip it (with an explicit notice) when run against pre-3.15
# interpreters; the project grammar target is the latest stable CPython.

groups = [[1, 2], [3, 4], [2]]
flat = [*items for items in groups]
unique = {*items for items in groups}
merged = {**mapping for mapping in [
    {"alpha": 1, "shared": "old"},
    {"beta": 2, "shared": "new"},
]}
expanded_gen = (*items for items in groups)

print(flat)
print(sorted(unique))
print([(key, merged[key]) for key in sorted(merged)])
print(list(expanded_gen))
print(sum(*items for items in groups))  # bare generator-expression argument


class AsyncChunks:
    def __init__(self, chunks):
        self.chunks = chunks
        self.index = 0

    def __aiter__(self):
        return self

    async def __anext__(self):
        if self.index >= len(self.chunks):
            raise StopAsyncIteration
        chunk = self.chunks[self.index]
        self.index += 1
        return chunk


async def async_comprehension_probe():
    # PEP 798 also allows starred results in asynchronous comprehensions.
    flattened = [*chunk async for chunk in AsyncChunks([[7, 8], [9]])]
    return flattened


async def async_generator_syntax_probe():
    # This is deliberately not called: the transpiler currently materializes
    # generator expressions as lists, so it validates/translates the 3.15
    # grammar here without claiming CPython's async-generator runtime model.
    return (*chunk async for chunk in AsyncChunks([[10, 11]]))


import asyncio
print(asyncio.run(async_comprehension_probe()))
