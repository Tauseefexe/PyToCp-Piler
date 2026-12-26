# Regression fixture for Python's RHS-first assignment order and the
# left-to-right evaluation order of receiver/index/slice target expressions.
import asyncio


class Receiver:
    def __getitem__(self, index):
        print("load", index)
        return 40

    def __setitem__(self, index, value):
        print("store", index, value)

    def __delitem__(self, index):
        print("delete", index)


shared = Receiver()


def target(label):
    print("target", label)
    return shared


def index(label, value):
    print("index", label)
    return value


def bound(label, value):
    print("bound", label)
    return value


def rhs():
    print("rhs")
    return 42


def unpack_rhs():
    print("unpack rhs")
    return [10, 20]


def aug_rhs():
    print("aug rhs")
    return 2


def mutate_aug_name():
    global aug_name_value
    print("aug name rhs")
    aug_name_value = 100
    return 2


def mutate_aug_dynamic():
    global aug_dynamic_value
    print("aug dynamic rhs")
    aug_dynamic_value = "y"
    return "z"


# RHS precedes target receiver and index; receiver precedes index.
target("plain")[index("plain", 1)] = rhs()

# Slice receiver and present bounds are evaluated in start/stop/step order.
target("slice")[bound("start", 2):bound("stop", 9):bound("step", 3)] = rhs()

# Attribute assignment also evaluates the RHS before its target object.
target("attribute store").value = rhs()
target("attribute chain first").value = target("attribute chain second").value = rhs()

# Chained targets are stored left-to-right after one RHS evaluation.
target("chain first")[index("chain first", 3)] = target("chain second")[index("chain second", 4)] = rhs()

# Exercise the slice branch for both the first and a chained store.
target("slice chain first")[bound("first start", 1):bound("first stop", 5)] = target("slice chain second")[bound("second start", 2):bound("second stop", 8)] = rhs()

# A complex target nested in an unpack happens after RHS evaluation and
# after the earlier plain-name target has been assigned.
first, target("unpack")[index("unpack", 5)] = unpack_rhs()
print("first", first)

# Slice targets are valid unpack leaves too. The RHS and destructuring run
# before the slice receiver and its start/stop bounds, which run in order.
slice_target_data = [0, 1, 2, 3, 4]


def slice_target_receiver():
    print("slice target receiver")
    return slice_target_data


def unpack_slice_rhs():
    print("unpack slice rhs")
    return ("slice first", [8, 9, 10])


slice_first, slice_target_receiver()[bound("unpack slice start", 1):bound("unpack slice stop", 3)] = unpack_slice_rhs()
print("slice first", slice_first)
print("slice target data", slice_target_data)

# Parenthesized single slice targets are still direct slice stores, not a
# one-element iterable-unpack.
parenthesized_slice_data = [0, 1, 2, 3]
(parenthesized_slice_data[1:3]) = [6, 7]
print("parenthesized slice data", parenthesized_slice_data)

# A lambda nested in a destructuring target is hoisted to that target's
# evaluation point: after the RHS, after the earlier name store, and after
# the subscript receiver has been evaluated.
lambda_target_data = [0, 1, 2, 3]


def lambda_target_receiver():
    print("lambda target receiver")
    return lambda_target_data


def lambda_target_default():
    print("lambda target default")
    return 2


def lambda_unpack_rhs():
    print("lambda unpack rhs")
    return ("lambda first", 99)


lambda_first, lambda_target_receiver()[(lambda index=lambda_target_default(): index)()] = lambda_unpack_rhs()
print("lambda first", lambda_first)
print("lambda target data", lambda_target_data)

# A `for` target can contain a slice target; receiver and bound expressions
# run once for each incoming item, after the item has been unpacked.
loop_slice_data = [0, 1, 2, 3]


def loop_slice_receiver():
    print("loop slice receiver")
    return loop_slice_data


for loop_value, loop_slice_receiver()[bound("loop start", 1):bound("loop stop", 2)] in [
    ("loop first", [20, 21]),
    ("loop second", [30]),
]:
    print("loop value", loop_value)
print("loop slice data", loop_slice_data)

# A target-local lambda default must be constructed after each loop target's
# earlier name has been bound, not once before the loop starts.
lambda_loop_data = [0, 0, 0]
for lambda_loop_index, lambda_loop_data[(lambda index=lambda_loop_index: index)()] in [
    (1, 11),
    (2, 22),
]:
    print("lambda loop index", lambda_loop_index)
print("lambda loop data", lambda_loop_data)

# Comprehension targets use the same nested-target assignment machinery,
# with the receiver and bounds re-evaluated for every iteration.
comp_slice_data = [0, 1, 2, 3]


def comp_slice_receiver():
    print("comp slice receiver")
    return comp_slice_data


comp_slice_values = [
    comp_value
    for comp_value, comp_slice_receiver()[bound("comp start", 1):bound("comp stop", 2)] in [
        ("comp first", [40, 41]),
        ("comp second", [50]),
    ]
]
print("comp slice values", comp_slice_values)
print("comp slice data", comp_slice_data)

# Lambdas in comprehension targets are recreated in the corresponding
# iteration, after earlier target names are bound for that iteration.
comp_lambda_data = [0, 0, 0]
comp_lambda_values = [
    comp_lambda_index
    for comp_lambda_index, comp_lambda_data[(lambda index=comp_lambda_index: index)()] in [
        (1, 111),
        (2, 222),
    ]
]
print("comp lambda values", comp_lambda_values)
print("comp lambda data", comp_lambda_data)

# Augmented subscript assignment reads its target before evaluating the RHS,
# and evaluates the receiver/index only once before the final store.
target("aug")[index("aug", 6)] += aug_rhs()

# Augmented attribute assignment evaluates the object and loads its current
# attribute before evaluating the RHS, then writes back through that object.
shared.value = 40
target("aug attribute").value += aug_rhs()
print("aug attribute result", shared.value)

# Deletion evaluates each receiver before its index/slice bounds.
del target("delete")[index("delete", 7)]
del target("delete slice")[bound("delete start", 1):bound("delete stop", 8):bound("delete step", 2)]

# A simple augmented name target is read before its RHS is evaluated.
aug_name_value = 10
aug_name_value += mutate_aug_name()
print("aug name result", aug_name_value)
aug_dynamic_value = "x"
aug_dynamic_value += mutate_aug_dynamic()
print("aug dynamic result", aug_dynamic_value)


async def async_target_rhs():
    print("async target rhs")
    return ("async first", [70, 71])


async def async_target_start():
    print("async target start")
    return 1


async def async_target_stop():
    print("async target stop")
    return 3


async def async_target_assignment():
    async_data = [0, 1, 2, 3]

    def async_target_receiver():
        print("async target receiver")
        return async_data

    async_first, async_target_receiver()[await async_target_start():await async_target_stop()] = await async_target_rhs()
    print("async first", async_first)
    print("async target data", async_data)


asyncio.run(async_target_assignment())
