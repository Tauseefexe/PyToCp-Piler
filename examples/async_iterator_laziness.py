# Regression coverage for per-item async iteration and async comprehensions.
# The body must run after each awaited __anext__, not after eager draining.
import asyncio


class AsyncValues:
    def __init__(self, values):
        self.values = values
        self.index = 0
        self.calls = 0

    def __aiter__(self):
        return self

    async def __anext__(self):
        self.calls += 1
        if self.index >= len(self.values):
            raise StopAsyncIteration
        value = self.values[self.index]
        self.index += 1
        return value


async def main():
    source = AsyncValues([1, 2, 3])
    async for value in source:
        print("async pull", value, source.calls)
        break

    source = AsyncValues([4, 5, 6])
    values = [value async for value in source]
    print("async comprehension", values, source.calls)

    async_source = AsyncValues([15, 16])
    async_target_values = [async_source async for async_source in async_source]
    print("async comprehension target scope", async_target_values, async_source.calls)

    default_source = AsyncValues([7, 8])
    callback = lambda items=[value async for value in default_source]: items
    print("lambda default async comprehension", callback(), default_source.calls)

    nested_source = AsyncValues([9])

    def nested_default(items=[value async for value in nested_source]):
        return items

    print("nested def default async comprehension", nested_default(), nested_source.calls)

    decorated_source = AsyncValues([10])

    def attach_items(items):
        def decorate(function):
            return function

        return decorate

    @attach_items([value async for value in decorated_source])
    def decorated_callback():
        return "decorated"

    print("decorator async comprehension", decorated_callback(), decorated_source.calls)

    filtered_source = AsyncValues([11, 12, 13, 14])
    filtered = [value async for value in filtered_source if value % 2 == 0]
    print("filtered async comprehension", filtered, filtered_source.calls)

    set_source = AsyncValues([1, 2, 1])
    unique = {value async for value in set_source}
    print("async set comprehension", sorted(unique), set_source.calls)

    dict_source = AsyncValues([1, 2, 3])
    mapping = {value: value * 10 async for value in dict_source if value > 1}
    print("async dict comprehension", sorted(mapping.items()), dict_source.calls)

    pairs = [
        (left, right)
        async for left in AsyncValues([1, 2])
        async for right in AsyncValues([3, 4])
    ]
    print("multiple async comprehension clauses", pairs)


asyncio.run(main())
