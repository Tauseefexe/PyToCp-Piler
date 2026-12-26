# Async generators are lazy: creating one does not execute its body. Each
# __anext__/asend request resumes it through exactly one async yield.
import asyncio


def make_trace():
    return []


async def stream(trace):
    trace.append("started")
    print("body started", trace)
    received = yield "ready"
    print("received", received)
    await asyncio.sleep(0)
    yield received + 1
    trace.append("finished")
    print("body finished", trace)


async def letters():
    yield "a"
    await asyncio.sleep(0)
    yield "b"


async def main():
    trace = make_trace()
    generator = stream(trace)
    print("created", trace)
    first = await generator.__anext__()
    print("first", first, trace)
    second = await generator.asend(40)
    print("second", second, trace)
    try:
        await generator.__anext__()
    except StopAsyncIteration:
        print("exhausted", trace)

    async for letter in letters():
        print("letter", letter)


asyncio.run(main())
