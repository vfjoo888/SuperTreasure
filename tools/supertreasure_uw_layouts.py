"""Generate 16:10, 21:9 and 32:9 UI & HUD layout mods for Captain Toad: Treasure Tracker."""
import argparse
import os
import struct


def unyaz0(data: bytes) -> bytes:
    if data[:4] != b'Yaz0':
        return data
    out_len = struct.unpack_from('>I', data, 4)[0]
    out = bytearray(out_len)
    src = 16
    dst = 0
    mask = 0
    bits = 0
    while dst < out_len:
        if bits == 0:
            mask = data[src]
            src += 1
            bits = 8
        if mask & 0x80:
            out[dst] = data[src]
            src += 1
            dst += 1
        else:
            b1 = data[src]
            b2 = data[src + 1]
            src += 2
            copy_src = dst - (((b1 & 0x0F) << 8) | b2) - 1
            if (b1 >> 4) == 0:
                length = data[src] + 0x12
                src += 1
            else:
                length = (b1 >> 4) + 2
            for _ in range(length):
                out[dst] = out[copy_src]
                copy_src += 1
                dst += 1
        mask = (mask << 1) & 0xFF
        bits -= 1
    return bytes(out)


def yaz0_store(data: bytes) -> bytes:
    """Valid Yaz0 stream using literal 8-byte groups (fast and exact)."""
    n = len(data)
    out = bytearray(b'Yaz0')
    out += struct.pack('>I', n)
    out += b'\x00' * 8
    for i in range(0, n, 8):
        chunk = data[i : i + 8]
        out.append(0xFF)
        out += chunk
    return bytes(out)


def sarc_nodes(sarc: bytes):
    assert sarc[:4] == b'SARC'
    hdr_len = struct.unpack_from('<H', sarc, 4)[0]
    data_off = struct.unpack_from('<I', sarc, 12)[0]
    sfat_off = hdr_len
    node_cnt = struct.unpack_from('<H', sarc, sfat_off + 6)[0]
    sfnt_off = sfat_off + 12 + node_cnt * 16 + 8
    nodes = []
    for i in range(node_cnt):
        no = sfat_off + 12 + i * 16
        name_off = (struct.unpack_from('<I', sarc, no + 4)[0] & 0xFFFFFF) * 4
        s_off, e_off = struct.unpack_from('<II', sarc, no + 8)
        end = sarc.index(0, sfnt_off + name_off)
        name = sarc[sfnt_off + name_off : end].decode('utf-8')
        nodes.append((name, no, data_off + s_off, data_off + e_off))
    return nodes


def sarc_get(sarc: bytes, target: str) -> bytes | None:
    for name, _, s, e in sarc_nodes(sarc):
        if name == target:
            return sarc[s:e]
    return None


def sarc_replace(sarc: bytes, replacements: dict[str, bytes]) -> bytes:
    nodes = sarc_nodes(sarc)
    data_off = struct.unpack_from('<I', sarc, 12)[0]
    header_and_tables = bytearray(sarc[:data_off])
    new_data = bytearray()
    for name, no, s, e in nodes:
        blob = replacements.get(name, sarc[s:e])
        pad = (-len(new_data)) & 7
        if pad:
            new_data += b'\x00' * pad
        start = len(new_data)
        new_data += blob
        end = len(new_data)
        struct.pack_into('<II', header_and_tables, no + 8, start, end)
    out = bytearray(bytes(header_and_tables) + bytes(new_data))
    struct.pack_into('<I', out, 8, len(out))
    return bytes(out)


def flyt_sections(b: bytes):
    assert b[:4] == b'FLYT'
    cnt = struct.unpack_from('<H', b, 0x10)[0]
    off = struct.unpack_from('<H', b, 0x06)[0]
    for _ in range(cnt):
        if off + 8 > len(b):
            break
        tag = b[off : off + 4]
        sz = struct.unpack_from('<I', b, off + 4)[0]
        yield off, tag, sz
        off += sz


def pane_name(b: bytes, off: int) -> str:
    return b[off + 12 : off + 36].split(b'\x00', 1)[0].decode('utf-8', 'replace')


def wrap_panes(b: bytes, targets: tuple[tuple[str, float], ...]) -> bytes:
    """Wrap named panes in a UW_<name> parent pan1 shifted horizontally by `shift`."""
    out = bytearray(b)
    for name, shift in targets:
        sections = list(flyt_sections(out))
        found = [
            (i, o, s)
            for i, (o, t, s) in enumerate(sections)
            if t in (b'pan1', b'pic1', b'prt1', b'wnd1', b'txt1') and pane_name(out, o) == name
        ]
        if len(found) != 1:
            continue
        i, o, _ = found[0]
        j = i + 1
        if j < len(sections) and sections[j][1] == b'usd1':
            j += 1
        if j < len(sections) and sections[j][1] == b'pas1':
            depth = 0
            while j < len(sections):
                typ = sections[j][1]
                if typ == b'pas1':
                    depth += 1
                elif typ == b'pae1':
                    depth -= 1
                    if depth == 0:
                        j += 1
                        break
                j += 1
            if depth:
                raise ValueError(f'unbalanced pane tree for {name}')
        end = sections[j][0] if j < len(sections) else len(out)
        root_o, _, root_size = next(
            (a, t, c) for a, t, c in sections if t == b'pan1' and pane_name(out, a) == 'RootPane'
        )
        parent = bytearray(out[root_o : root_o + root_size])
        parent[12:36] = ('UW_' + name).encode('utf-8').ljust(24, b'\x00')[:24]
        struct.pack_into('<fff', parent, 0x2C, shift, 0.0, 0.0)
        struct.pack_into('<fff', parent, 0x38, 0.0, 0.0, 0.0)
        struct.pack_into('<ff', parent, 0x44, 1.0, 1.0)
        original = out[o:end]
        out[o:end] = parent + b'pas1' + struct.pack('<I', 8) + original + b'pae1' + struct.pack('<I', 8)
        struct.pack_into('<I', out, 0x0C, len(out))
        struct.pack_into('<H', out, 0x10, struct.unpack_from('<H', out, 0x10)[0] + 3)
    return bytes(out)


SKIP_WIDEN_NAMES = {
    'img_1PTV',
    'img_1PHandheld',
    'img_2PShare',
    'img_2PJ1',
    'img_2PJ2',
    'PicLight',
    'PicLight_00',
    'PicLight_01',
}


def shift_control_guide_pages(b: bytes, page_mult: float) -> bytes:
    """Push off-screen carousel pages (at +/-1280, +2560) further out so they stay hidden in ultrawide."""
    out = bytearray(b)
    pages = {'Page_1PHandheld', 'Page_2PShare', 'Page_2PJ1', 'Page_2PJ2'}
    for o, t, _ in flyt_sections(out):
        if t != b'pan1':
            continue
        nm = pane_name(out, o)
        if nm in pages:
            px = struct.unpack_from('<f', out, o + 0x2C)[0]
            if abs(px) >= 1000.0:
                struct.pack_into('<f', out, o + 0x2C, px * page_mult)
    return bytes(out)


def scale_control_guide_scroll_bflan(b: bytes, page_mult: float) -> bytes:
    """Scale +/-1280 and +/-1300 scroll keyframes in PauseMenuControlGuide_ControlInfo_Scroll_*.bflan."""
    out = bytearray(b)
    for off in range(0, len(out) - 4, 2):
        val = struct.unpack_from('<f', out, off)[0]
        if abs(abs(val) - 1280.0) < 1.0 or abs(abs(val) - 1300.0) < 1.0:
            struct.pack_into('<f', out, off, val * page_mult)
    return bytes(out)


def patch_title_logo_appear_boot(b: bytes) -> bytes:
    """Keep Title pane alpha at 255 during frames 0..30 in TitleLogo_AppearBoot.bflan."""
    if b[:4] != b'FLAN':
        return b
    out = bytearray(b)
    pos = struct.unpack_from('<H', out, 0x0C)[0]
    while pos + 8 <= len(out):
        magic = out[pos:pos + 4]
        sz = struct.unpack_from('<I', out, pos + 4)[0]
        if sz < 8:
            break
        if magic == b'pai1':
            npane = struct.unpack_from('<H', out, pos + 0x10)[0]
            ptbl = pos + struct.unpack_from('<I', out, pos + 0x14)[0]
            for p in range(npane):
                poff = pos + struct.unpack_from('<I', out, ptbl + 4 * p)[0]
                end = out.find(b'\x00', poff, poff + 0x1C)
                pname = out[poff:(end if end != -1 else poff + 0x1C)]
                if pname != b'Title':
                    continue
                ntag = out[poff + 0x1C]
                for t in range(ntag):
                    toff = poff + struct.unpack_from('<I', out, poff + 0x20 + 4 * t)[0]
                    if out[toff:toff + 4] != b'FLVC':
                        continue
                    nentry = out[toff + 4]
                    for e in range(nentry):
                        eoff = toff + struct.unpack_from('<I', out, toff + 8 + 4 * e)[0]
                        _, tgt, ctype, nkeys = struct.unpack_from('<BBHH', out, eoff)
                        if tgt == 16 and ctype == 2 and nkeys >= 2:
                            koff = eoff + struct.unpack_from('<I', out, eoff + 8)[0]
                            for k in range(2):
                                frame, val, slope = struct.unpack_from('<3f', out, koff + k * 12)
                                if frame <= 30.0 and val < 255.0:
                                    struct.pack_into('<3f', out, koff + k * 12, frame, 255.0, 0.0)
        pos += sz
    return bytes(out)


def widen_full_panes(b: bytes, factor: float, explicit_names: tuple[str, ...] = ('ParEdgeGlow',)) -> bytes:
    """Widen centered full-screen background/bar/fade panes to match the target aspect ratio."""
    out = bytearray(b)
    for o, t, _ in flyt_sections(out):
        if t not in (b'pic1', b'wnd1', b'prt1'):
            continue
        nm = pane_name(out, o)
        if nm in SKIP_WIDEN_NAMES:
            continue
        if t == b'prt1' and nm not in explicit_names:
            continue
        px = struct.unpack_from('<f', out, o + 0x2C)[0]
        w = struct.unpack_from('<f', out, o + 0x4C)[0]
        if nm in explicit_names or (w >= 1200.0 and abs(px) <= 8.0):
            struct.pack_into('<f', out, o + 0x4C, w * factor)
    return bytes(out)


# Specific HUD / menu edge-anchoring rules for Captain Toad: Treasure Tracker.
ANCHOR_RULES: dict[str, dict[str, tuple[tuple[str, int], ...]]] = {
    'StageSceneLayout.szs': {
        'blyt/StageSceneLayout.bflyt': (
            ('CountrerPlayer', -1),
            ('CounterCoin', -1),
            ('CheckpointCounterItem', -1),
            ('CounterItem', -1),
            ('CounterTime', 1),
            ('GuideMenu', 1),
        ),
    },
    'CourseSelect.szs': {
        'blyt/CourseSelect.bflyt': (
            ('GuideT01', -1),
            ('GuideT00', -1),
            ('GuideAmiibo', 1),
        ),
    },
    'ButtonPixelToad.szs': {
        'blyt/ButtonPixelToad.bflyt': (
            ('Mover', 1),
        ),
    },
    'ButtonBack.szs': {
        'blyt/ButtonBack.bflyt': (
            ('Button', -1),
        ),
    },
    'ButtonBackParts.szs': {
        'blyt/ButtonBackParts.bflyt': (
            ('Button', -1),
        ),
    },
    'SeasonSelect.szs': {
        'blyt/SeasonSelect.bflyt': (
            ('GuideT00', -1),
            ('GuideT01', -1),
            ('ParButtonTrickArt', -1),
        ),
    },
    'PauseMenu.szs': {
        'blyt/PauseMenu.bflyt': (
            ('TxtStage', -1),
            ('FrameSetting1P2P', -1),
            ('FrameSetting', 1),
            ('FrameSettingHelp', 1),
        ),
    },
    'TitleLogo.szs': {
        'blyt/TitleLogo.bflyt': (
            ('TxtNintendo', 1),
            ('TxtVer.', 1),
        ),
    },
    'FilterAiming.szs': {
        'blyt/FilterAiming.bflyt': (
            ('A', 1),
            ('B', 1),
        ),
    },
    'ScreenEdgeGlowParts.szs': {
        'blyt/ScreenEdgeGlowParts.bflyt': (
            ('Txt1P', 1),
            ('Txt2P', 1),
        ),
    },
    'WindowMessage.szs': {
        'blyt/WindowMessage.bflyt': (
            ('TxtIconA', 1),
            ('IconA', 1),
        ),
    },
    'AmiiboWindowMessage.szs': {
        'blyt/AmiiboWindowMessage.bflyt': (
            ('TxtIconA', 1),
            ('IconA', 1),
        ),
    },
    'AmiiboGuideBoot.szs': {
        'blyt/AmiiboGuideBoot.bflyt': (
            ('Button', 1),
        ),
    },
}

ASPECTS = {
    '16-10': (16.0 / 10.0) / (16.0 / 9.0),
    '21-9': (64.0 / 27.0) / (16.0 / 9.0),
    '32-9': 2.0,
}


def process_szs(src_path: str, dst_path: str, aspect_key: str, factor: float, fn: str) -> bool:
    raw = open(src_path, 'rb').read()
    is_yaz0 = raw[:4] == b'Yaz0'
    outer = unyaz0(raw)
    if outer[:4] != b'SARC':
        return False
    lyarc = sarc_get(outer, 'layout.lyarc')
    if not lyarc or lyarc[:4] != b'SARC':
        return False

    bg_scale = factor * 1.03 if factor > 1.0 else factor
    file_anchors = ANCHOR_RULES.get(fn, {})
    half_shift = 640.0 * (factor - 1.0)
    page_mult = 2.0 if (fn == 'PauseMenuControlGuide.szs' and factor > 1.0) else 1.0
    ly_repl: dict[str, bytes] = {}
    for bname, _, s, e in sarc_nodes(lyarc):
        orig = lyarc[s:e]
        if bname.endswith('.bflyt'):
            mod = orig
            if bname in file_anchors:
                targets = tuple((pname, sign * half_shift) for pname, sign in file_anchors[bname])
                mod = wrap_panes(mod, targets)
            if page_mult != 1.0:
                mod = shift_control_guide_pages(mod, page_mult)
            mod = widen_full_panes(mod, bg_scale)
            if mod != orig:
                ly_repl[bname] = mod
        elif page_mult != 1.0 and bname.endswith('.bflan') and 'ControlInfo_Scroll_' in bname:
            mod = scale_control_guide_scroll_bflan(orig, page_mult)
            if mod != orig:
                ly_repl[bname] = mod
        elif fn == 'TitleLogo.szs' and bname == 'anim/TitleLogo_AppearBoot.bflan':
            mod = patch_title_logo_appear_boot(orig)
            if mod != orig:
                ly_repl[bname] = mod

    if not ly_repl:
        return False

    new_lyarc = sarc_replace(lyarc, ly_repl)
    new_outer = sarc_replace(outer, {'layout.lyarc': new_lyarc})
    blob = yaz0_store(new_outer) if is_yaz0 else new_outer
    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    with open(dst_path, 'wb') as f:
        f.write(blob)
    return True


def generate(romfs_dir: str, mods_dir: str) -> None:
    layout_dir = os.path.join(romfs_dir, 'LayoutData')
    if not os.path.isdir(layout_dir):
        raise FileNotFoundError(f'LayoutData not found: {layout_dir}')
    szs_files = sorted(f for f in os.listdir(layout_dir) if f.endswith('.szs'))
    for aspect_key, factor in ASPECTS.items():
        out_dir = os.path.join(mods_dir, f'00-uw-map-hud-{aspect_key}', 'romfs', 'LayoutData')
        count = 0
        for fn in szs_files:
            if process_szs(os.path.join(layout_dir, fn), os.path.join(out_dir, fn), aspect_key, factor, fn):
                count += 1
        print(f'00-uw-map-hud-{aspect_key}: generated {count} layout archives (factor={factor:.4f})')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--romfs', default='private/supertreasure/extract/romfs', help='Extracted romfs directory')
    p.add_argument('--mods', default='mods', help='Output mods directory')
    args = p.parse_args()
    generate(args.romfs, args.mods)


if __name__ == '__main__':
    main()
