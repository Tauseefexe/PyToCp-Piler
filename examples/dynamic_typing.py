flag = True
if flag:
    value = 42
else:
    value = "fallback"
print(value)

mode = "strict"
if mode == "strict":
    result = 1.5
elif mode == "loose":
    result = "loose-mode"
else:
    result = None
print(result)
