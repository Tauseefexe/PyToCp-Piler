# class / OOP support: single inheritance, self, __init__, super(), attributes.

class Animal:
    def __init__(self, name, sound):
        self.name = name
        self.sound = sound
        self.energy = 10

    def speak(self):
        print(self.name + " says " + self.sound)

    def rest(self, amount):
        self.energy += amount
        return self.energy


class Dog(Animal):
    def __init__(self, name):
        super().__init__(name, "Woof")
        self.tricks = []

    def speak(self):
        super().speak()
        print(self.name + " wags its tail")

    def learn(self, trick):
        self.tricks.append(trick)


class Puppy(Dog):
    def speak(self):
        super().speak()
        print("(but it's just a puppy)")


a = Animal("Generic", "...")
a.speak()
print(a.rest(5))

d = Dog("Rex")
d.speak()
d.learn("sit")
d.learn("stay")
print(d.tricks)
print(d.rest(3))

p = Puppy("Biscuit")
p.speak()

# attribute read/write, including chained and augmented assignment
d.energy = 20
print(d.energy)
d.energy += 7
print(d.energy)

c1 = Animal("A", "x")
c2 = Animal("B", "y")
c1.energy = c2.energy = 50
print(c1.energy, c2.energy)

# bound methods are first-class values
speak_fn = d.speak
speak_fn()

# a class with no explicit __init__ (and no base) still constructs fine
class Empty:
    def ping(self):
        return "pong"

e = Empty()
print(e.ping())

# isinstance-free custom exception-ish class usage (plain attribute access)
class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

    def __repr__(self):
        return "Point(" + str(self.x) + ", " + str(self.y) + ")"

    def add(self, other):
        return Point(self.x + other.x, self.y + other.y)

p1 = Point(1, 2)
p2 = Point(3, 4)
p3 = p1.add(p2)
print(p3.x, p3.y)
