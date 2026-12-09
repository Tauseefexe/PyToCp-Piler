nums = [5, 3, 9, 1]
nums.append(7)
nums.sort()
print(nums)
print(nums[0], nums[-1], nums[1:3])

point = (3, 4)
print(point, point[0], point[1])

unique = {1, 2, 2, 3, 3, 3}
unique.add(4)
print(sorted(unique))

ages = {"alice": 30, "bob": 25}
ages["cara"] = 40
for name, age in ages.items():
    print(name, "is", age)
print(ages.get("dave", -1))

letters = list("hello")
print(letters)
print(len(letters), len(ages), len(unique))

words = "the quick brown fox".split(" ")
print(words)
print(" ".join(words))
