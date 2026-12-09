age = 20
if age < 13:
    print("child")
elif age < 20:
    print("teen")
elif age < 65:
    print("adult")
else:
    print("senior")

score = 85
if score >= 90:
    grade = "A"
elif score >= 80:
    grade = "B"
elif score >= 70:
    grade = "C"
else:
    grade = "F"
print("grade:", grade)

x = 0
if x:
    print("truthy int")
else:
    print("falsy int")

s = ""
if s:
    print("truthy str")
else:
    print("falsy str")

lst = []
if lst:
    print("truthy list")
else:
    print("falsy list")

n = None
if n == None:
    print("n is none-ish (fallback)")
elif not n:
    print("n is falsy")
else:
    print("n is truthy")

if True and False:
    print("unreachable")
elif True or False:
    print("reachable via or")
