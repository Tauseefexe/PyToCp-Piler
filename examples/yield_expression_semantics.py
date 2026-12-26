events = []

def mark(label):
    print("side", label)
    return label

def combine(*args):
    print("combined", args)

def values():
    sent = yield 10
    yield sent + 2
    return 99

g = values()
print("first", next(g))
print("second", g.send(5))
try:
    next(g)
except StopIteration as e:
    print("return", e.value)


def nested_print():
    print("nested", (yield 3) + 4)
    yield 8

h = nested_print()
print("pause", next(h))
print("resume", h.send(6))


def ordered_call():
    combine(mark("before"), (yield "pause"), mark("after"))
    yield "done"

q = ordered_call()
print("ordered", next(q))
print("ordered resume", q.send("sent"))


def bool_gen():
    value = yield "bool-left"
    result = value and (yield "bool-right")
    yield result

b = bool_gen()
print("bool pause", next(b))
print("bool false", b.send(False))


def ternary_gen():
    take_true = yield "ternary-cond"
    result = (yield "ternary-true") if take_true else (yield "ternary-false")
    yield result

t = ternary_gen()
print("ternary pause", next(t))
print("ternary false branch", t.send(False))
print("ternary result", t.send("chosen"))


def compare_gen():
    result = 0 < 1 < (yield "compare-middle") < 4
    yield result

c = compare_gen()
print("compare pause", next(c))
print("compare result", c.send(3))


def compare_short_circuit():
    result = 5 < 1 < (yield "must-not-yield")
    yield result

cs = compare_short_circuit()
print("compare short-circuit", next(cs))


def delegated():
    yield 2
    return 7

def delegate_expr():
    result = 1 + (yield from delegated())
    yield result

d = delegate_expr()
print("delegate item", next(d))
print("delegate result", next(d))


def fstring_gen():
    text = f"value={(yield 'fstring-value')}"
    yield text

f = fstring_gen()
print("fstring pause", next(f))
print("fstring result", f.send(42))


def comp_gen():
    result = [x * 2 for x in (yield "comprehension-source")]
    yield result

co = comp_gen()
print("comprehension pause", next(co))
print("comprehension result", co.send([1, 2, 3]))


def subscript_gen():
    value = [10, 20][(yield "subscript-index")]
    yield value

s = subscript_gen()
print("subscript pause", next(s))
print("subscript result", s.send(1))
