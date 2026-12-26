class IndexReceiver:
    def __getitem__(self, index):
        return index

    def __setitem__(self, index, value):
        print("set", index, value)

    def __delitem__(self, index):
        print("delete", index)


def make_receiver():
    print("base")
    return IndexReceiver()


def make_indices():
    print("indices")
    return [3, 4]


def make_first_spread():
    print("first spread")
    return [5, 6]


def make_last_index():
    print("last index")
    return 7


def slice_bound(label, value):
    print(label)
    return value


receiver = IndexReceiver()
print(receiver[*[1, 2]])
print(receiver[*[1, 2],])
print(receiver[0, *[1, 2]])
print(receiver[*[]])
print(receiver[*make_first_spread(), make_last_index()])
print(make_receiver()[*make_indices()])
print(receiver[1:5, *[2, 3]])
print(receiver[*[], 4:8:2])
print(receiver[:3], receiver[2:], receiver[::], receiver[::-1])
slice_value = receiver[1:5:2]
print(slice_value, slice_value.start, slice_value.stop, slice_value.step)
print(slice_value.indices(10))
print(receiver[1:5] == receiver[1:5])
print(receiver[slice_bound("start", 2):slice_bound("stop", 9):slice_bound("step", 3), *[]])
receiver[1:5] = [8]
del receiver[::2]
receiver[1:3, *[4]] = 9
del receiver[1:3, *[4]]
