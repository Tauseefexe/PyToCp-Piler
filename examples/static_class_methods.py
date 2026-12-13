class MathUtils:
    @staticmethod
    def add(a, b):
        return a + b

    @staticmethod
    def greet():
        return "hello from static"

    def instance_method(self, x):
        return self.add(x, 1)


m = MathUtils()
print(m.add(10, 20))
print(m.greet())
print(m.instance_method(5))
