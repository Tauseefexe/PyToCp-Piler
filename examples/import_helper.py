PI = 3.14159

def square(x):
    return x * x

def greet(name):
    return "Hello, " + name + "!"

class Counter:
    def __init__(self, start):
        self.value = start
    def increment(self):
        self.value += 1
        return self.value

print("import_helper loaded")
