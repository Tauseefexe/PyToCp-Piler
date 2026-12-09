import asyncio


async def compute(x):
    await asyncio.sleep(0)
    return x * x


async def main():
    a = await compute(3)
    b = await compute(a)
    print("sequential:", a, b)

    results = await asyncio.gather(compute(1), compute(2), compute(3))
    print("gather:", results)

    task = asyncio.create_task(compute(10))
    result = await task
    print("task:", result)


class AsyncResource:
    def __init__(self, name):
        self.name = name

    async def __aenter__(self):
        print("opening", self.name)
        return self

    async def __aexit__(self, exc_type, exc, tb):
        print("closing", self.name)
        return False


class AsyncCounter:
    def __init__(self, n):
        self.n = n

    def __aiter__(self):
        self.i = 0
        return self

    async def __anext__(self):
        if self.i >= self.n:
            raise StopAsyncIteration
        v = self.i
        self.i += 1
        return v


async def use_resources():
    async with AsyncResource("db") as r:
        print("using", r.name)
    total = 0
    async for v in AsyncCounter(4):
        total += v
    print("counter total:", total)


asyncio.run(main())
asyncio.run(use_resources())


class RetryableError(Exception):
    pass


class NetworkTimeout(RetryableError):
    pass


def fetch(ok):
    if not ok:
        raise NetworkTimeout("connection timed out")
    return "data"


try:
    fetch(False)
except RetryableError as e:
    print("retry caught:", e)

print(fetch(True))
