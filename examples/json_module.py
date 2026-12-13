import json

data = {"name": "Alice", "age": 30, "active": True, "tags": ["a", "b"], "score": 3.14, "extra": None}
s = json.dumps(data)
print(s)

s2 = json.dumps(data, indent=2, sort_keys=True)
print(s2)

parsed = json.loads(s)
print(parsed == data)
print(parsed["name"], parsed["age"], parsed["active"], parsed["tags"], parsed["score"], parsed["extra"])

print(json.loads("[1, 2, 3]"))
print(json.loads("true"))
print(json.loads("null"))
print(json.loads('"hello\\nworld"'))
print(json.loads("3.14"))
print(json.loads("-42"))
print(json.loads('{"a": {"b": [1, 2, {"c": 3}]}}'))

try:
    json.loads("{invalid}")
except json.JSONDecodeError as e:
    print("caught:", type(e).__name__)

print(json.dumps([1, 2, 3]))
print(json.dumps("hello \"world\"\n"))
print(json.dumps({1: "a", 2: "b"}))
print(json.dumps(None))
print(json.dumps([]))
print(json.dumps({}))
