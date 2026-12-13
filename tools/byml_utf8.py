"""Re-encode Wii U Shift-JIS BYML strings as UTF-8 for the Switch build.

The Wii U game stores Japanese names (camera classes such as "並行[シングル]",
area names, ...) in Shift-JIS, while the Switch executable compares them as
UTF-8. Unmatched camera classes fall back to the stage default camera.
Only little-endian BYML v1/v2/v3 is handled (run swap_byml first).
"""
import struct
import sys
sys.setrecursionlimit(max(sys.getrecursionlimit(), 20000))
from pathlib import Path

STR, ARR, DICT, TABLE = 0xa0, 0xc0, 0xc1, 0xc2
SCALARS = (0xd0, 0xd1, 0xd2, 0xd3, 0xff)


def _decode(raw):
    try:
        raw.decode('utf-8')
        return raw
    except UnicodeDecodeError:
        return raw.decode('cp932').encode('utf-8')


def _table(d, off):
    if not off:
        return []
    if d[off] != TABLE:
        raise ValueError('Expected string table')
    n = struct.unpack_from('<I', d, off)[0] >> 8
    offs = struct.unpack_from('<%dI' % (n + 1), d, off + 4)
    return [d[off + offs[i]:d.index(0, off + offs[i])] for i in range(n)]


def parse(d):
    if d[:2] != b'YB':
        raise ValueError('Expected little-endian BYML')
    version = struct.unpack_from('<H', d, 2)[0]
    koff, voff, root = struct.unpack_from('<3I', d, 4)
    keys, vals = _table(d, koff), _table(d, voff)

    def value(kind, pos):
        raw = struct.unpack_from('<I', d, pos)[0]
        if kind in (ARR, DICT):
            return node(raw)
        if kind == STR:
            return (STR, vals[raw])
        if kind in SCALARS:
            return (kind, raw)
        raise ValueError('Unsupported BYML value %#x' % kind)

    cache = {}

    def node(off):
        # Nodes can be shared (and Links can form cycles): parse each once.
        if off in cache:
            return cache[off]
        kind = d[off]
        n = struct.unpack_from('<I', d, off)[0] >> 8
        body = []
        item = cache[off] = (kind, body)
        if kind == DICT:
            for i in range(n):
                p = off + 4 + 8 * i
                k = struct.unpack_from('<I', d, p)[0] & 0xffffff
                body.append((keys[k], value(d[p + 3], p + 4)))
        elif kind == ARR:
            start = off + 4 + ((n + 3) & ~3)
            body.extend(value(d[off + 4 + i], start + 4 * i) for i in range(n))
        else:
            raise ValueError('Unsupported BYML node %#x' % kind)
        return item

    return version, (node(root) if root else None)


def _walk(root):
    seen, stack = set(), [root]
    while stack:
        item = stack.pop()
        if item[0] in (ARR, DICT):
            if id(item) in seen:
                continue
            seen.add(id(item))
            for v in item[1]:
                stack.append(v[1] if item[0] == DICT else v)
        yield item


def _strings(root, keys, vals):
    for kind, body in _walk(root):
        if kind == STR:
            vals.add(body)
        elif kind == DICT:
            keys.update(k for k, _ in body)


def _map(root, fn):
    memo = {}

    def go(item):
        kind, body = item
        if kind == STR:
            return (STR, fn(body))
        if kind not in (ARR, DICT):
            return item
        if id(item) in memo:
            return memo[id(item)]
        new = []
        memo[id(item)] = out = (kind, new)
        for v in body:
            new.append((fn(v[0]), go(v[1])) if kind == DICT else go(v))
        return out

    return go(root)


def write(version, root):
    keys, vals = set(), set()
    if root:
        _strings(root, keys, vals)
    keys, vals = sorted(keys), sorted(vals)
    kidx = {k: i for i, k in enumerate(keys)}
    vidx = {v: i for i, v in enumerate(vals)}
    out = bytearray(16)

    def table(strs):
        if not strs:
            return 0
        off = len(out)
        head = 4 + 4 * (len(strs) + 1)
        offs, blob = [], bytearray()
        for s in strs:
            offs.append(head + len(blob))
            blob += s + b'\0'
        offs.append(head + len(blob))
        out.extend(struct.pack('<I', TABLE | (len(strs) << 8)))
        out.extend(struct.pack('<%dI' % len(offs), *offs))
        out.extend(blob)
        out.extend(bytes(-len(out) % 4))
        return off

    koff, voff = table(keys), table(vals)

    emitted = {}

    def emit(item):
        if id(item) in emitted:
            return emitted[id(item)]
        kind, body = item
        off = emitted[id(item)] = len(out)
        if kind == DICT:
            body = sorted(body, key=lambda kv: kidx[kv[0]])
            out.extend(struct.pack('<I', DICT | (len(body) << 8)))
            slots = []
            for k, v in body:
                slots.append(len(out) + 4)
                out.extend(struct.pack('<I', kidx[k] | (v[0] << 24)) + bytes(4))
            for slot, (_, v) in zip(slots, body):
                struct.pack_into('<I', out, slot, scalar(v))
        else:
            out.extend(struct.pack('<I', ARR | (len(body) << 8)))
            out.extend(bytes(v[0] for v in body))
            out.extend(bytes(-len(out) % 4))
            base = len(out)
            out.extend(bytes(4 * len(body)))
            for i, v in enumerate(body):
                struct.pack_into('<I', out, base + 4 * i, scalar(v))
        return off

    def scalar(v):
        kind, body = v
        if kind in (ARR, DICT):
            return emit(v)
        if kind == STR:
            return vidx[body]
        return body

    root_off = emit(root) if root else 0
    struct.pack_into('<2sH3I', out, 0, b'YB', version, koff, voff, root_off)
    return bytes(out)


def to_utf8(data):
    """Return (converted_bytes, changed_string_count)."""
    version, root = parse(data)
    if root is None:
        return data, 0
    changed = set()

    def fn(s):
        t = _decode(s)
        if t != s:
            changed.add(s)
        return t

    if not any(_decode(s) != s for s in _all_strings(root)):
        return data, 0
    root = _map(root, fn)
    return write(version, root), len(changed)


def _all_strings(root):
    keys, vals = set(), set()
    _strings(root, keys, vals)
    return keys | vals


def _same(a, b, memo=None):
    """Structural comparison that tolerates shared and cyclic nodes."""
    memo = set() if memo is None else memo
    stack = [(a, b)]
    while stack:
        x, y = stack.pop()
        if x[0] != y[0] or (x[0] not in (ARR, DICT) and x != y):
            return False
        if x[0] not in (ARR, DICT):
            continue
        if (id(x), id(y)) in memo:
            continue
        memo.add((id(x), id(y)))
        if len(x[1]) != len(y[1]):
            return False
        if x[0] == DICT:
            xs, ys = sorted(x[1], key=lambda kv: kv[0]), sorted(y[1], key=lambda kv: kv[0])
            if [k for k, _ in xs] != [k for k, _ in ys]:
                return False
            stack.extend((u[1], v[1]) for u, v in zip(xs, ys))
        else:
            stack.extend(zip(x[1], y[1]))
    return True


def _selftest(data):
    version, root = parse(data)
    again = write(version, root)
    v2, r2 = parse(again)
    if v2 != version or not ((root is None and r2 is None) or _same(root, r2)):
        raise ValueError('BYML rewrite round trip failed')


if __name__ == '__main__':
    for name in sys.argv[1:]:
        p = Path(name)
        d = p.read_bytes()
        _selftest(d)
        new, n = to_utf8(d)
        print(p.name, 'strings re-encoded:', n)
