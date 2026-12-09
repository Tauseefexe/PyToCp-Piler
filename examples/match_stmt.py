class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y


def literal_test(x):
    match x:
        case 0:
            return "zero"
        case 1 | 2 | 3:
            return "small"
        case -1:
            return "neg one"
        case "hello":
            return "greeting"
        case True:
            return "true"
        case None:
            return "none"
        case _:
            return "other"


def capture_and_guard(x):
    match x:
        case n if n < 0:
            return f"negative {n}"
        case 0:
            return "zero"
        case n if n % 2 == 0:
            return f"even {n}"
        case n:
            return f"odd {n}"


def sequence_test(seq):
    match seq:
        case []:
            return "empty"
        case [x]:
            return f"one:{x}"
        case [x, y]:
            return f"two:{x},{y}"
        case [first, *rest]:
            return f"first:{first} rest:{rest}"


def sequence_fixed_with_tail(seq):
    match seq:
        case [1, 2, *rest, 9]:
            return f"matched rest={rest}"
        case _:
            return "no match"


def mapping_test(d):
    match d:
        case {"type": "point", "x": x, "y": y}:
            return f"point {x},{y}"
        case {"type": "circle", "r": r, **extra}:
            return f"circle r={r} extra={extra}"
        case {}:
            return "empty dict"
        case _:
            return "unknown"


def class_test(obj):
    match obj:
        case Point(x=0, y=0):
            return "origin"
        case Point(x=0, y=y):
            return f"on y-axis at {y}"
        case Point(x=x, y=0):
            return f"on x-axis at {x}"
        case Point(x=x, y=y):
            return f"point at {x},{y}"
        case _:
            return "not a point"


def or_pattern_with_binding(x):
    match x:
        case [1, y] | [y, 1]:
            return f"has a 1, other={y}"
        case _:
            return "no 1"


def as_pattern_test(x):
    match x:
        case [1, 2] as whole:
            return f"matched {whole}"
        case _:
            return "no match"


def wildcard_and_nested(x):
    match x:
        case (0, 0):
            return "origin tuple"
        case (x, _) if x > 0:
            return "positive x, any y"
        case _:
            return "other"


for v in [0, 1, 2, 3, -1, "hello", True, None, 99]:
    print("literal_test", v, "->", literal_test(v))

for v in [-5, 0, 4, 7]:
    print("capture_and_guard", v, "->", capture_and_guard(v))

for v in [[], [10], [1, 2], [1, 2, 3, 4]]:
    print("sequence_test", v, "->", sequence_test(v))

for v in [[1, 2, 5, 6, 9], [1, 2, 9], [1, 5, 9], [0, 1, 2]]:
    print("sequence_fixed_with_tail", v, "->", sequence_fixed_with_tail(v))

for v in [
    {"type": "point", "x": 1, "y": 2},
    {"type": "circle", "r": 5, "color": "red"},
    {},
    {"foo": "bar"},
]:
    print("mapping_test", v, "->", mapping_test(v))

class_inputs = [Point(0, 0), Point(0, 5), Point(5, 0), Point(3, 4), "not a point"]
for v in class_inputs:
    label = v if isinstance(v, str) else f"Point({v.x},{v.y})"
    print("class_test", label, "->", class_test(v))

for v in [[1, 9], [9, 1], [2, 3]]:
    print("or_pattern_with_binding", v, "->", or_pattern_with_binding(v))

for v in [[1, 2], [1, 3]]:
    print("as_pattern_test", v, "->", as_pattern_test(v))

for v in [(0, 0), (5, 10), (-1, 10)]:
    print("wildcard_and_nested", v, "->", wildcard_and_nested(v))
