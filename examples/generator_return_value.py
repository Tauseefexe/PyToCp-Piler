# PEP 380 generator completion values are exposed as StopIteration.value.
# Both bare return and return None have a None value and no StopIteration args.
def bare_return():
    yield "bare"
    return


def none_return():
    yield "none"
    return None


def value_return():
    yield "value"
    return 42


def value_through_finally(events):
    try:
        yield "through finally"
        events.append("return expression")
        return 51
    finally:
        events.append("finally")


def value_overridden_by_finally():
    try:
        yield "overridden"
        return 61
    finally:
        return 62


def drain(label, iterator):
    print(label, next(iterator))
    try:
        next(iterator)
    except StopIteration as exc:
        print(label, repr(exc.value), exc.args, repr(exc), exc.__dict__)


drain("bare", bare_return())
drain("none", none_return())
drain("value", value_return())

trace = []
drain("finally", value_through_finally(trace))
print("finally trace", trace)
drain("override", value_overridden_by_finally())

# StopIteration.value is a writable data attribute independent of args, and
# it is not part of the exception instance's ordinary __dict__.
manual = StopIteration(7)
print("manual", manual.value, manual.args, manual.__dict__)
manual.value = 8
print("manual updated", manual.value, manual.args, manual.__dict__)
