import re


def show(label, action):
    try:
        print(label, "=>", action())
    except Exception as error:
        print(label, type(error).__name__ + ":", error)


class PositionIndex:
    def __index__(self):
        return 1


print("index position", re.compile("a").match("ba", PositionIndex()).span())
show("float position", lambda: re.compile("a").match("ba", 1.5))
show("huge position", lambda: re.compile("a").match("a", 10 ** 100))
show("float flags", lambda: re.compile("a", 1.5))
show("huge flags", lambda: re.compile("a", 10 ** 100))
show("invalid pattern type", lambda: re.compile(42))
show("invalid text type", lambda: re.compile("a").match(42))
