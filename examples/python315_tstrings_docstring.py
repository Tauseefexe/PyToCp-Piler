# A first-statement t-string is not a docstring and still evaluates its field.
t"{print('t-string expression evaluated')}"
print("module body continues")
