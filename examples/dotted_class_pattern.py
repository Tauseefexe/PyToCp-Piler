# Dotted class names are part of Python's class-pattern grammar.
class Point:
    __match_args__ = ("x",)

    def __init__(self, x):
        self.x = x

class Namespace:
    Point = Point

match Point(7):
    case Namespace.Point(7):
        print("dotted class pattern")
    case _:
        print("no match")
