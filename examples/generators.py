# Generator function (`yield`/`yield from`) coverage - a real CPython
# differential test. See DOCUMENTATION.md and GenTask's doc comment in
# runtime/pyrt.hpp for this engine's generator model: a generator `def`
# compiles to a genuine, lazily-resumed C++20 coroutine (`co_yield`/
# `co_return`) wrapped as an ordinary pull-based `K::Iterator` value -
# NOT eager whole-body materialization into a list. This means truly
# infinite generators (`while True: yield ...` with no internal bound at
# all, relying purely on an external consumer `break`ing out early) work
# correctly and lazily, exactly like real CPython - see
# `truly_infinite_counter` near the bottom of this file. Side effects
# (e.g. a `print` inside the generator body) also happen at the correct,
# real interleaved point - only when the consumer actually resumes the
# generator for its next value - rather than all at once up front.
#
# Disclosed, deliberate narrowings vs. real CPython: `.send(value)`/
# `.throw()`/`.close()` are not implemented (a generator is only ever
# consumed via the plain iterator protocol - `for`/`next()`/unpacking/
# comprehensions); see examples/known_limitations/ for the one case
# that's a hard compile error rather than silently different: `x = yield
# value` (using `yield` as a value-producing expression anywhere other
# than a bare expression-statement), since nothing can ever be "sent"
# into a resume point without `.send()` support. `GeneratorExit` is not
# injected into a generator that's abandoned mid-iteration and garbage-
# collected without being fully drained (its `finally:` cleanup, if any,
# simply never runs in that case - an already-rare, explicitly non-
# deterministic-timing pattern in real Python too).


def count_up(n):
    i = 0
    while i < n:
        yield i
        i = i + 1


def squares(n):
    for i in range(n):
        yield i * i


def early_return(n):
    for i in range(n):
        if i == 3:
            return
        yield i


def delegate():
    yield 1
    yield 2
    yield from [10, 20, 30]
    yield 3


def fib_gen(n):
    a, b = 0, 1
    for _ in range(n):
        yield a
        a, b = b, a + b


def bare_yield():
    yield
    yield 1


class Counter:
    def __init__(self, n):
        self.n = n

    def gen(self):
        for i in range(self.n):
            yield i * 2


for x in count_up(5):
    print(x)

print(list(count_up(3)))
print(sum(count_up(10)))

g = count_up(3)
print(next(g))
print(next(g))
print(next(g))
try:
    next(g)
except StopIteration:
    print("StopIteration caught")

print(list(squares(5)))
print(list(early_return(10)))
print(list(delegate()))
print(list(fib_gen(10)))
print(list(bare_yield()))

c = Counter(4)
print(list(c.gen()))

# A generator that terminates ON ITS OWN after a large-but-finite number
# of yields works fine, same as always, even though a consumer only ever
# drains the first few values via `break`.


def counts_up_to_a_million():
    i = 0
    while i <= 1000000:
        yield i
        i += 1


vals = []
for x in counts_up_to_a_million():
    vals.append(x)
    if x >= 5:
        break
print(vals)


# A genuinely infinite generator - NO internal bound at all, relying
# purely on the consumer's `break` to end iteration - real Python's
# defining "truly lazy" generator pattern. Only ever pulls exactly as
# many values as the consumer asks for; the rest of the (infinite) body
# never executes. This would hang forever under the engine's old eager-
# materialization model; it now works correctly and instantly.
def truly_infinite_counter():
    i = 0
    while True:
        yield i
        i += 1


vals2 = []
for x in truly_infinite_counter():
    vals2.append(x)
    if x >= 7:
        break
print(vals2)

# Likewise, chaining two generators via `yield from` stays fully lazy
# through the whole chain, so delegating to an infinite generator and
# breaking from the consumer still terminates immediately.
def delegate_to_infinite():
    yield -1
    yield from truly_infinite_counter()


vals3 = []
for x in delegate_to_infinite():
    vals3.append(x)
    if len(vals3) >= 5:
        break
print(vals3)
