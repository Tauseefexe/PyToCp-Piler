# List/set/dict comprehension targets live in an implicit scope. The first
# iterable is evaluated in the surrounding scope, and walruses still bind to
# the nearest real function/module scope.

module_list_target = "module-list"
module_list_result = [module_list_target * 2 for module_list_target in [1, 2, 3]]
print(module_list_result, module_list_target)

module_dict_target = "module-dict"
module_dict_result = {module_dict_target: module_dict_target * 10 for module_dict_target in [1, 2]}
print(module_dict_result, module_dict_target)

module_set_target = "module-set"
module_set_result = {module_set_target * 2 for module_set_target in [1, 2, 3]}
print(sorted(module_set_result), module_set_target)

# The outer iterable sees the enclosing binding even when its name is also
# the comprehension target.
module_source = [3, 1, 2]
module_source_result = [module_source for module_source in module_source]
print(module_source_result, module_source)

module_range_target = 4
module_range_result = [module_range_target for module_range_target in range(module_range_target)]
print(module_range_result, module_range_target)


def parameter_shadow(loop_value):
    values = [loop_value * 2 for loop_value in range(4)]
    return loop_value, values

print(parameter_shadow(91))

module_global_target = "module-global"

def global_target_shadow():
    global module_global_target
    values = [module_global_target for module_global_target in [1, 2]]
    return values, module_global_target

print(global_target_shadow())


def outer_iterable_target():
    values = [4, 2, 1]
    result = [values for values in values]
    return result, values

print(outer_iterable_target())


def unpacked_targets():
    left, right = "outer-left", "outer-right"
    values = [left + right for left, right in [(1, 2), (3, 4)]]
    return left, right, values

print(unpacked_targets())


def nested_same_target():
    return [(item, [item for item in range(3)]) for item in range(2)]

print(nested_same_target())


def genexp_with_nested_listcomp():
    return list((item, [item for item in range(2)]) for item in range(3))

print(genexp_with_nested_listcomp())


def late_bound_comp_closures():
    target = "outer-target"
    callbacks = [lambda: target for target in range(3)]
    return [callback() for callback in callbacks], target

print(late_bound_comp_closures())


def walrus_from_comprehension():
    destination = "outer-destination"
    last_seen = None
    values = [(last_seen := item) for destination in [1, 2, 3] for item in [destination]]
    return destination, last_seen, values

print(walrus_from_comprehension())

module_last_seen = "before"
module_walrus_values = [(module_last_seen := item) for item in [7, 8]]
print(module_walrus_values, module_last_seen)


def nonlocal_walrus_from_comprehension():
    stored = 0

    def inner():
        nonlocal stored
        values = [(stored := item) for item in [4, 5]]
        return values

    return inner(), stored

print(nonlocal_walrus_from_comprehension())


def nonlocal_target_shadow():
    stored = "outer-stored"

    def inner():
        nonlocal stored
        values = [stored for stored in [6, 7]]
        return values, stored

    return inner(), stored

print(nonlocal_target_shadow())
