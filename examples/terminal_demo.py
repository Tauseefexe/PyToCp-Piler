def squares(limit):
    return [value * value for value in range(1, limit + 1)]


values = squares(5)
print("squares:", values)
print("sum of squares:", sum(values))
