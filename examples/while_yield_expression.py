def direct():
    count = 0
    while (yield "continue?"):
        count += 1
    else:
        print("else", count)
    yield count

g = direct()
print("first", next(g))
print("second", g.send(True))
try:
    g.send(False)
except StopIteration:
    print("ended")


def nested():
    count = 0
    while bool((yield "nested?")):
        count += 1
        if count == 2:
            break
    else:
        print("nested else", count)
    yield count

h = nested()
print("nested first", next(h))
print("nested next", h.send(True))
print("nested next2", h.send(True))
try:
    print("nested result", h.send(False))
except StopIteration:
    print("nested ended")
