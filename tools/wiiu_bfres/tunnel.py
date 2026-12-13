"""Translate Shadow Tunnel's flat lighting resources from AAMP v1 to v2."""
import struct


def lighting(src, template):
    if src[:8] != b'AAMP\1\0\0\0' or template[:8] != b'AAMP\2\0\0\0':
        raise ValueError('Expected Wii U and Switch AAMP lighting')
    def word(p):
        return struct.unpack_from('<I', src, p)[0]
    if src[24:28] != b'xml\0' or word(36) != 0:
        raise ValueError('Expected flat XML parameter archive')
    count = word(40)
    objects = bytearray()
    params = bytearray()
    pool = bytearray()
    strings = bytearray()
    refs = []
    pos = 44
    for i in range(count):
        size, n, name = struct.unpack_from('<III', src, pos)
        objects.extend(struct.pack('<IHH', name, (8*(count-i)+len(params))//4, n))
        q = pos+16
        for _ in range(n):
            length, kind, key = struct.unpack_from('<III', src, q)
            value = src[q+12:q+length]
            if kind in (7,8):
                if not value.endswith(b'\0'):
                    raise ValueError('Invalid AAMP string')
                buf = strings
            else:
                if len(value) != {0:1, 1:4, 2:4, 3:8, 4:12, 6:16}.get(kind):
                    raise ValueError('Unexpected lighting parameter')
                buf = pool
            refs.append((len(params), buf is strings, len(buf), kind))
            params.extend(struct.pack('<II', key, 0))
            buf.extend(value)
            buf.extend(bytes(-len(buf)%4))
            q += length
        if q != pos+size:
            raise ValueError('Inconsistent AAMP object length')
        pos = q
    if pos != len(src):
        raise ValueError('Unexpected AAMP trailing data')
    for offset, string, index, kind in refs:
        delta = len(params)-offset+index+(len(pool) if string else 0)
        struct.pack_into('<I', params, offset+4, kind<<24 | delta//4)
    head = bytearray(template[:64])
    struct.pack_into('<I', head, 12, 64+len(objects)+len(params)+len(pool)+len(strings))
    struct.pack_into('<IIII', head, 28, count, len(refs), len(pool), len(strings))
    struct.pack_into('<H', head, 62, count)
    return bytes(head+objects+params+pool+strings)


RESOURCES = ('DepthShadow.bagldptsdw', 'DirectionalLight.bagldirlit', 'AreaParamList.baglapl')


def apply_tunnel(scene, slot, stage):
    """Keep the original ShadowArea and its horizontal light and clipping volumes."""
    from zlib import crc32
    scene[slot + 'Design.byml'] = (stage / 'ShadowTunnelStageDesign.byml').read_bytes()
    for key in RESOURCES:
        scene[key] = lighting((stage / key).read_bytes(), scene[key])
    # Wii U's 0.2 intensity leaves almost no contrast with the Switch sky
    # and ambient lighting. Adjust only the default directional light RGB.
    key = 'DirectionalLight.bagldirlit'
    data = bytearray(scene[key])
    name, offset, count = struct.unpack_from('<IHH', data, 64)
    if name != 0x3aa876fa:
        raise ValueError('Missing default directional light')
    start = 64 + 4*offset
    for p in range(start, start+8*count, 8):
        h, field = struct.unpack_from('<II', data, p)
        if h == crc32(b'Color') and field >> 24 == 6:
            struct.pack_into('<fff', data, p + 4*(field & 0xffffff), 10., 9., 8.)
            scene[key] = bytes(data)
            return
    raise ValueError('Missing directional light color')
