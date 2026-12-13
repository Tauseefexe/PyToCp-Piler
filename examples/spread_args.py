def add3(a, b, c):
    return a + b + c

nums = [1, 2, 3]
print(add3(*nums))

def greet(name, greeting="Hello", punctuation="!"):
    return f"{greeting}, {name}{punctuation}"

kwargs = {"greeting": "Hi", "punctuation": "?"}
print(greet("World", **kwargs))

def mixed(a, b, c, d):
    return a * 1000 + b * 100 + c * 10 + d

print(mixed(1, *[2, 3], d=4))

def forward(*args, **kwargs):
    return add3(*args)

print(forward(10, 20, 30))

def combine(a, b, c):
    return f"{a}-{b}-{c}"

part1 = ["x"]
part2 = {"c": "z", "b": "y"}
print(combine(*part1, **part2))

counter = [0]
def sideeffect():
    counter[0] += 1
    return [counter[0], counter[0] + 1]

def two_args(a, b):
    return a + b

print(two_args(*sideeffect()))
print(counter[0])
