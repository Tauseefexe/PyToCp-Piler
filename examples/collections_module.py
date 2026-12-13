from collections import deque, defaultdict, Counter, OrderedDict, namedtuple

# deque
d = deque([1, 2, 3])
d.append(4)
d.appendleft(0)
print(list(d))
print(d.pop(), d.popleft())
print(list(d))
d2 = deque(maxlen=3)
for i in range(5):
    d2.append(i)
print(list(d2))
d.rotate(1)
print(list(d))
d.rotate(-1)
print(list(d))
print(len(d), 2 in d)

# defaultdict
dd = defaultdict(list)
dd['a'].append(1)
dd['a'].append(2)
dd['b'].append(3)
print(dict(dd.items()))
dd2 = defaultdict(int)
dd2['x'] += 5
print(dd2['x'], dd2['y'])

# Counter
c = Counter("abracadabra")
print(c['a'], c['b'], c['z'])
print(c.most_common(2))
c2 = Counter(['a', 'a', 'b'])
print((c2 + Counter(['a'])).most_common())
print(sorted(c.elements()) == sorted("abracadabra"))
print(c.total())

# OrderedDict
od = OrderedDict()
od['x'] = 1
od['y'] = 2
od['z'] = 3
print(list(od.items()))
od.move_to_end('x')
print(list(od.keys()))
print(od.popitem())

# namedtuple
Point = namedtuple('Point', ['x', 'y'])
p = Point(1, 2)
print(p.x, p.y)
print(p)
print(p == Point(1, 2))
print(p == (1, 2))
print(tuple(p))
print(len(p), p[0], p[1])
print(p._asdict())
p2 = p._replace(x=10)
print(p2)
print(Point._make([5, 6]))

Point3 = namedtuple('Point3', 'x y z')
p3 = Point3(1, 2, 3)
print(p3)

WithDefault = namedtuple('WithDefault', ['a', 'b'], defaults=[99])
wd = WithDefault(1)
print(wd)
