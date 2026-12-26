class Box:
    pass


def assignment_target():
    values = [0, 0, 0]
    values[(yield "assign-index")] = (yield "assign-rhs")
    yield values


def assignment_target_receiver():
    (yield "receiver")[ (yield "receiver-index") ] = (yield "receiver-rhs")
    yield "receiver-stored"


def attribute_target_receiver():
    (yield "attribute-object").value = (yield "attribute-rhs")
    yield "attribute-stored"


def chained_target():
    values = [0, 0]
    saved = values[(yield "chain-index")] = (yield "chain-rhs")
    yield saved, values


def nested_target():
    values = [0, 0]
    first, values[(yield "nested-index")] = (4, 5)
    yield first, values


def slice_target():
    values = [0, 1, 2, 3]
    values[(yield "slice-start"):(yield "slice-stop")] = (yield "slice-rhs")
    yield values


def augmented_name():
    value = 5
    value += (yield "aug-name-rhs")
    yield value


def augmented_subscript():
    values = [10]
    values[(yield "aug-index")] += (yield "aug-rhs")
    yield values


def augmented_attribute():
    box = Box()
    box.value = 4
    box.value += (yield "aug-attr-rhs")
    yield box.value


def loop_target():
    values = [0]
    for values[(yield "for-index")] in [4, 5]:
        yield values[0]
    yield values


def delete_target():
    values = [0, 1, 2]
    del values[(yield "del-index")]
    yield values


def assertion():
    assert (yield "assert-condition"), (yield "assert-message")
    yield "assert-ok"


def if_condition():
    if (yield "if-condition"):
        yield "if-true"
    else:
        yield "if-false"


def for_iterable():
    for value in (yield "for-iterable"):
        yield value


def exception_yield():
    try:
        raise ValueError("caught")
    except ValueError as error:
        yield "handled"
        yield str(error)


def yield_in_raise_cause():
    try:
        raise ValueError((yield "raise-value")) from (yield "raise-cause")
    except ValueError as error:
        yield str(error)
        yield str(error.__cause__)


g = assignment_target()
print("assign pause", next(g))
print("assign index", g.send(8))
print("assign result", g.send(1))

receiver_values = [0]
g_receiver = assignment_target_receiver()
print("receiver rhs", next(g_receiver))
print("receiver pause", g_receiver.send(13))
print("receiver index", g_receiver.send(receiver_values))
print("receiver result", g_receiver.send(0), receiver_values)

receiver_box = Box()
g_attr = attribute_target_receiver()
print("attribute rhs", next(g_attr))
print("attribute object", g_attr.send(21))
print("attribute result", g_attr.send(receiver_box), receiver_box.value)

h = chained_target()
print("chain pause", next(h))
print("chain index", h.send(9))
print("chain result", h.send(1))

i = nested_target()
print("nested index", next(i))
print("nested result", i.send(1))

j = slice_target()
print("slice rhs", next(j))
print("slice start", j.send([8]))
print("slice stop", j.send(1))
print("slice result", j.send(3))

k = augmented_name()
print("aug name pause", next(k))
print("aug name result", k.send(7))

m = augmented_subscript()
print("aug subscript index", next(m))
print("aug subscript rhs", m.send(0))
print("aug subscript result", m.send(5))

n = augmented_attribute()
print("aug attr pause", next(n))
print("aug attr result", n.send(6))

o = loop_target()
print("for target index 1", next(o))
print("for target value 1", o.send(0))
print("for target index 2", next(o))
print("for target value 2", o.send(0))
print("for target final", next(o))

p = delete_target()
print("delete index", next(p))
print("delete result", p.send(1))

q = assertion()
print("assert true condition", next(q))
print("assert true result", q.send(True))
r = assertion()
print("assert false condition", next(r))
print("assert false message", r.send(False))
try:
    r.send("boom")
except AssertionError as error:
    print("assert false raised", str(error))

s = if_condition()
print("if condition", next(s))
print("if result", s.send(True))
t = for_iterable()
print("for iterable", next(t))
print("for item 1", t.send([30, 40]))
print("for item 2", next(t))
u = exception_yield()
print("except yield", next(u))
print("except resume", next(u))
try:
    next(u)
except StopIteration:
    print("except complete")
v = yield_in_raise_cause()
print("raise value", next(v))
print("raise cause", v.send("original message"))
print("raise caught", v.send(ValueError("explicit cause")))
print("cause value", next(v))
try:
    next(v)
except StopIteration:
    print("raise complete")
