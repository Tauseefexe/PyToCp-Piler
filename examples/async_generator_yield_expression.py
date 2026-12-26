import asyncio

async def gen():
    total = (yield "send-value") + 1
    await asyncio.sleep(0)
    print("total", total)
    yield total * 2

async def main():
    g = gen()
    print("first", await g.__anext__())
    print("second", await g.asend(8))
    try:
        await g.__anext__()
    except StopAsyncIteration:
        print("done")

asyncio.run(main())
