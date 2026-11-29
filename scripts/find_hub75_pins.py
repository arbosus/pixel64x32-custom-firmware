import sys
data = open(sys.argv[1], 'rb').read()
valid = set(range(0, 34)) - set(range(6, 12)) - {20, 24, 28, 29, 30, 31}
hits = []
for i in range(len(data) - 14):
    w = data[i:i+14]
    vals = [b if b < 128 else b - 256 for b in w]
    pins = [v for v in vals if v != -1]
    if vals.count(-1) > 1:
        continue
    if all(v in valid for v in pins) and len(set(pins)) == len(pins) and len(pins) >= 13:
        hits.append((i, vals))
for i, v in hits:
    ctx = data[max(0, i-8):i].hex()
    print(hex(i), v, 'pre:', ctx)
print(len(hits), 'hits')
