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


asyncio.run(main())
