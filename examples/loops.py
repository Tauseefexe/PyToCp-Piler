for i in range(5):
    print("i =", i)

total = 0
for i in range(1, 11):
    total += i
print("sum 1..10 =", total)

n = 0
while n < 5:
    if n == 2:
        n += 1
        continue
    print("n =", n)
    n += 1
    if n == 4:
        break

for ch in "abc":
    print("char:", ch)

for x in [10, 20, 30]:
    print("x:", x)

# `break` inside a match-case suite still targets the surrounding loop.
match_loop_values = []
for match_loop_item in [0, 1, 2]:
    match match_loop_item:
        case 1:
            match_loop_values.append(match_loop_item)
            break
else:
    match_loop_values.append("else")
print("match loop break:", match_loop_values)

# A `for` loop variable retains its *last successfully iterated* value
# after the loop ends normally (not a "one past the end" value) - this is
# a real, common Python idiom worth guarding as a regression test.
for i in range(5):
    pass
print("after range(5) loop, i =", i)        # 4, not 5

for i in range(10, 0, -3):
    pass
print("after descending range loop, i =", i)  # 1, not -2
