# assert
assert 1 + 1 == 2
assert len([1, 2, 3]) == 3, "length should be 3"
print("assertions passed")

# del - item/slice deletion
nums = [10, 20, 30, 40, 50]
del nums[1]
print(nums)
del nums[1:3]
print(nums)

prices = {"apple": 1, "banana": 2, "cherry": 3}
del prices["banana"]
print(prices)

# chained assignment
a = b = c = 0
a += 1
print(a, b, c)

grid = [[0, 0], [0, 0]]
grid[0][0] = grid[1][1] = 9
print(grid)

# for/while ... else
for i in range(3):
    print("loop", i)
else:
    print("loop finished without break")

target = 7
found = False
for n in [1, 3, 5, 9]:
    if n == target:
        found = True
        break
else:
    print(f"{target} not found")

# raw strings
path = r"C:\Users\name\file.txt"
print(path)

pattern = r"\d+\.\d+"
print(pattern)
