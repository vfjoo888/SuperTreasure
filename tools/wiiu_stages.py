"""Inspect a local Captain Toad Wii U dump and stage converted BYML, KCL and optional BFRES for testing.

The output is intermediate data, not a playable mod. No game files are bundled.
"""
import argparse
from pathlib import Path
import struct

from supertreasure_uw_layouts import unyaz0, sarc_nodes
from byml_utf8 import to_utf8

STAGES = ("EnterCatMario", "SideWaveDesert", "ShadowTunnel", "RouteDokanTour")


def archive(path):
    with path.open('rb') as f:
        header = f.read(16)
    if header[:4] == b'Yaz0' and int.from_bytes(header[4:8], 'big') > 128 << 20:
        raise ValueError(f"Oversized archive: {path}")
    data = unyaz0(path.read_bytes())
    if data[:4] != b'SARC':
        raise ValueError(f"Not SARC: {path}")
    if data[6:8] == b'\xff\xfe':
        return {name: data[start:end] for name, _, start, end in sarc_nodes(data)}
    if data[6:8] != b'\xfe\xff' or data[20:24] != b'SFAT':
        raise ValueError(f"Invalid SARC: {path}")
    offset = struct.unpack_from('>I', data, 12)[0]
    count = struct.unpack_from('>H', data, 26)[0]
    files = {}
    for i in range(count):
        _, name, start, end = struct.unpack_from('>4I', data, 32 + 16 * i)
        pos = 40 + 16 * count + (name & 0xffffff) * 4
        if not name >> 24 or not pos < offset or not start <= end <= len(data) - offset:
            raise ValueError(f"Invalid SARC entry: {path}")
        key = data[pos:data.index(0, pos, offset)].decode()
        files[key] = data[offset + start:offset + end]
    return files


def swap_byml(data):
    """Swap BYML v1/v2 in place in a copy, preserving offsets and shared nodes."""
    if data[:4] not in (b'BY\0\1', b'BY\0\2', b'YB\1\0', b'YB\2\0'):
        raise ValueError("Expected BYML v1/v2")
    order = 'big' if data[:2] == b'BY' else 'little'
    out = bytearray(data)
    seen = set()

    def swap(pos, size=4):
        if pos + size > len(data):
            raise ValueError("Truncated BYML")
        raw = data[pos:pos + size]
        out[pos:pos + size] = raw[::-1]
        return int.from_bytes(raw, order)

    def value(kind, pos):
        raw = swap(pos)
        if kind in (0xc0, 0xc1):
            node(raw)
        elif kind not in (0xa0, 0xd0, 0xd1, 0xd2, 0xd3, 0xff):
            raise ValueError(f"Unsupported BYML value {kind:#x}")

    def node(pos):
        if pos in seen:
            return
        if not 16 <= pos <= len(data) - 4:
            raise ValueError("Invalid BYML offset")
        seen.add(pos)
        count = swap(pos + 1, 3)
        kind = data[pos]
        pos += 4
        if kind == 0xc2:
            for i in range(count + 1):
                swap(pos + i * 4)
        elif kind == 0xc1:
            for i in range(count):
                key = pos + 8 * i
                swap(key, 3)
                value(data[key + 3], key + 4)
        elif kind == 0xc0:
            start = (pos + count + 3) & ~3
            for i in range(count):
                value(data[pos + i], start + 4 * i)
        else:
            raise ValueError(f"Unsupported BYML node {kind:#x}")

    swap(0, 2)
    swap(2, 2)
    for pos in (4, 8, 12):
        offset = swap(pos)
        if offset:
            node(offset)
    return bytes(out)


def swap_kcl(data, order='big'):
    """Convert single-model KCL 2.2, keeping the source triangle attributes."""
    if data[:4] != b'\x02\x02\0\0':
        raise ValueError("Expected KCL 2.2")
    out = bytearray(data)

    def word(pos):
        return int.from_bytes(data[pos:pos + 4], order)

    def flip(start, end, size=4):
        if not 0 <= start <= end <= len(data) or (end - start) % size:
            raise ValueError("Invalid KCL range")
        for pos in range(start, end, size):
            out[pos:pos + size] = data[pos:pos + size][::-1]

    if word(12) != 1 or word(8) != 88:
        raise ValueError("Expected one KCL model")
    base = word(88)
    prisms = base + word(base + 8)
    tree = base + word(base + 12)
    if not 92 <= base < prisms <= tree <= len(data) or (tree - prisms) % 20:
        raise ValueError("Invalid KCL model")
    flip(4, prisms)
    for pos in range(prisms, tree, 20):
        flip(pos, pos + 4)
        flip(pos + 4, pos + 16, 2)
        flip(pos + 16, pos + 20)
    # Each branch stores eight relative offsets. High-bit entries point to
    # 16-bit triangle lists, relative to the branch plus a two-byte bias.
    leaves = len(data)
    pos = tree
    while pos < leaves:
        node = tree + ((pos - tree) // 32) * 32
        offset = word(pos)
        if offset & 0x80000000:
            leaves = min(leaves, node + (offset & 0x7fffffff) + 2)
        pos += 4
    if pos != leaves or leaves >= len(data):
        raise ValueError("Invalid KCL tree")
    flip(tree, leaves)
    flip(leaves, len(data), 2)
    return bytes(out)


def verify_geometry(converted, reference, name):
    """Compare every byte except each prism's game-specific material ID."""
    if len(converted) != len(reference):
        raise ValueError(f"Different KCL sizes: {name}")
    base = struct.unpack_from('<I', converted, 88)[0]
    start, end = struct.unpack_from('<II', converted, base + 8)
    masked = bytearray(reference)
    for pos in range(base + start + 14, base + end, 20):
        masked[pos:pos + 2] = converted[pos:pos + 2]
    if masked != converted:
        raise ValueError(f"Geometry mismatch: {name}")


def convert_objects(content, stage, target, reference):
    collisions = configs = 0
    for path in sorted((content / 'ObjectData').glob(stage + '*.szs')):
        other = None
        for name, raw in archive(path).items():
            if not name.endswith(('.kcl', '.byml')):
                continue
            if not all(c.isascii() and (c.isalnum() or c in '_.-') for c in name):
                raise ValueError(f"Unexpected filename: {name}")
            if name.endswith('.kcl'):
                converted = swap_kcl(raw)
                if swap_kcl(converted, 'little') != raw:
                    raise ValueError(f"Failed KCL round trip: {name}")
                if reference:
                    if other is None:
                        other = archive(reference / 'ObjectData' / path.name)
                    verify_geometry(converted, other[name], name)
                collisions += 1
            else:
                converted = swap_byml(raw)
                if converted[:2] != b'YB' or swap_byml(converted) != raw:
                    raise ValueError(f"Failed BYML round trip: {name}")
                # Wii U strings are Shift-JIS; the Switch game matches UTF-8.
                converted = to_utf8(converted)[0]
                configs += 1
            folder = target / path.stem
            folder.mkdir(exist_ok=True)
            (folder / name).write_bytes(converted)
    return collisions, configs


def convert(content, out, reference=None):
    for stage in STAGES:
        target = out / stage
        target.mkdir(parents=True, exist_ok=True)
        for part in ('Map', 'Design', 'Sound'):
            stem = stage + 'Stage' + part
            files = archive(content / 'StageData' / (stem + '1.szs'))
            if stage == 'ShadowTunnel' and part == 'Design':
                from wiiu_bfres.tunnel import RESOURCES
                for resource in RESOURCES:
                    (target / resource).write_bytes(files[resource])
            for name in [stem + '.byml'] + (['CameraParam.byml'] if part == 'Map' else []):
                source = files[name]
                converted = swap_byml(source)
                if converted[:2] != b'YB' or swap_byml(converted) != source:
                    raise ValueError(f"Failed round trip: {stage}/{name}")
                converted = to_utf8(converted)[0]
                (target / name).write_bytes(converted)
        count, configs = convert_objects(content, stage, target, reference)
        print(f"{stage}: 4 stage BYML, {configs} object BYML and {count} KCL files converted and round-trip checked")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dump', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('--verify-3d-world', type=Path, help='Optional local Switch 3D World RomFS for geometry checks')
    parser.add_argument('--bfres-library', type=Path, help='Local KillzXGaming/BfresLibrary Git clone for experimental model conversion')
    parser.add_argument("--preview-hill", type=Path, help="Switch RomFS for an experimental prologue overlay")
    parser.add_argument("--preview-stage", choices=STAGES, default=STAGES[0],
                        help="Course used by --preview-hill (defaults to EnterCatMario)")
    parser.add_argument("--bonus-book", type=Path, help="Switch RomFS for an additive Wii U bonus book overlay")
    args = parser.parse_args()
    if args.bonus_book and not args.bfres_library:
        parser.error("--bonus-book requires --bfres-library")
    if args.preview_stage != STAGES[0] and not args.preview_hill:
        parser.error("--preview-stage requires --preview-hill")
    if args.preview_hill and not args.bfres_library:
        parser.error("--preview-hill requires --bfres-library")
    content = args.dump / 'content' if (args.dump / 'content').is_dir() else args.dump
    if args.out.exists():
        parser.error('Choose a new directory for the converted files')
    convert(content, args.out, args.verify_3d_world)
    if args.bfres_library:
        from wiiu_bfres.convert import convert_models, pack_objects
        convert_models(content, args.out, args.bfres_library, STAGES, archive, swap_byml)
        pack_objects(args.out, STAGES, archive)
        if args.preview_hill:
            from wiiu_bfres.preview import preview
            name = 'Hill' if args.preview_stage == STAGES[0] else args.preview_stage + 'Preview'
            preview(args.out, args.preview_hill, args.out / name / 'romfs',
                    archive, args.bfres_library, course=args.preview_stage)
        if args.bonus_book:
            from wiiu_bfres.book import build_book
            build_book(args.out, args.bonus_book, content, args.out / 'WiiU' / 'romfs',
                       archive, args.bfres_library, swap_byml)
