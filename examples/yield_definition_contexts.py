def identity(function):
    return function


class SimpleContext:
    def __enter__(self):
        return "entered"

    def __exit__(self, exc_type, exc_value, traceback):
        return False


def definition_default():
    def inner(value=(yield "default-value")):
        return value

    yield inner()


def decorator_expression():
    @(yield "decorator-value")
    def inner():
        return "decorated"

    yield inner()


def with_context_expression():
    with (yield "context-value") as value:
        yield value


def match_guard_expression(value):
    match value:
        case 1 if (yield "guard-value"):
            yield "matched"
        case _:
            yield "fallback"


first = definition_default()
print("default pause", next(first))
print("default result", first.send("sent-default"))

second = decorator_expression()
print("decorator pause", next(second))
print("decorator result", second.send(identity))

third = with_context_expression()
print("context pause", next(third))
print("context result", third.send(SimpleContext()))
try:
    next(third)
except StopIteration:
    print("context complete")

fourth = match_guard_expression(1)
print("guard pause", next(fourth))
print("guard result", fourth.send(True))
