# PEP 380: `yield from` forwards yielded items and evaluates to the
# delegated iterator's StopIteration.value.

def child():
    yield "child item"
    return 40


def relay_assignment():
    completion = yield from child()
    yield ("assignment completion", completion)
    return completion + 1


def relay_subscript_assignment():
    slot = [None]
    slot[0] = yield from child()
    yield ("subscript completion", slot[0])
    return slot[0]


def relay_return():
    return (yield from child())


def relay_nested():
    completion = yield from relay_assignment()
    return completion + 1


class CustomTerminator:
    def __iter__(self):
        return self

    def __next__(self):
        raise StopIteration(77)


class StopIterationChild(StopIteration):
    pass


class SubclassTerminator:
    def __iter__(self):
        return self

    def __next__(self):
        raise StopIterationChild(89)


class CustomValueTerminator:
    def __iter__(self):
        return self

    def __next__(self):
        completion = StopIteration("constructor argument")
        completion.value = 88
        raise completion


def relay_custom_iterator():
    return (yield from CustomTerminator())


def relay_stopiteration_subclass():
    return (yield from SubclassTerminator())


def relay_custom_value_iterator():
    return (yield from CustomValueTerminator())


def relay_through_finally(events):
    try:
        return (yield from child())
    finally:
        events.append("finally")


def drain(label, iterator):
    try:
        while True:
            print(label, next(iterator))
    except StopIteration as completion:
        print(label, "return", completion.value, completion.args)


drain("assignment", relay_assignment())
drain("subscript assignment", relay_subscript_assignment())
drain("return", relay_return())
drain("nested", relay_nested())
drain("custom", relay_custom_iterator())
drain("custom subclass", relay_stopiteration_subclass())
drain("custom value", relay_custom_value_iterator())

finally_events = []
drain("finally", relay_through_finally(finally_events))
print("finally events", finally_events)

# Exhaustion payloads remain ordinary StopIteration signals to consumers
# that only care about iteration termination; they discard `.value`.
def finite_values():
    yield 1
    yield 2
    return 999


print("list", list(finite_values()))
print("sum", sum(finite_values()))
print("max", max(finite_values()))
print("contains", 3 in finite_values())
print("map", list(map(lambda value: value + 1, finite_values())))
print("zip", list(zip(finite_values(), [10, 20, 30])))
for value in finite_values():
    print("for", value)
