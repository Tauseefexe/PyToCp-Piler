# CPython 3.15 changed the public ZeroDivisionError wording for complex
# division and powers. This target-version-only fixture keeps those strings
# covered without making older reference interpreters fail the same test.

def show(action):
    try:
        print(action())
    except Exception as error:
        print(type(error).__name__ + ":", error)


show(lambda: (0 + 0j) ** -1)
show(lambda: (0 + 0j) ** (1 + 1j))
show(lambda: 1 / (0j))
show(lambda: (1 + 1j) ** (2 ** 100))
show(lambda: (1 + 1j) ** -(2 ** 100))
