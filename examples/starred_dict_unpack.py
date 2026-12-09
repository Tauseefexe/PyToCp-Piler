a = [1, 2, 3]
b = [4, 5]

list_unpack = [*a, 99, *b]
print(list_unpack)

tuple_unpack = (*a, *b, 100)
print(tuple_unpack)

set_unpack = {*a, *b, 3}
print(sorted(set_unpack))

d1 = {"x": 1, "y": 2}
d2 = {"y": 20, "z": 30}
dict_unpack = {**d1, **d2, "w": 40}
print(dict_unpack)

dict_unpack_override = {**d1, "x": 100}
print(dict_unpack_override)

empty_list_unpack = [*[], *a]
print(empty_list_unpack)

nested = [*[*a, *b], "end"]
print(nested)


def f(*args, **kwargs):
    return (args, kwargs)


args_list = [1, 2, 3]
kwargs_dict = {"a": 1, "b": 2}
r = f(*args_list, **kwargs_dict)
print(r)


def g(x, y, z):
    return x + y + z


nums = (10, 20, 30)
print(g(*nums))
