"""Experimental Wii U stage overlays for an isolated test profile."""


import struct
from zlib import crc32


# Center X/Z, camera height, target height, far plane, FOV, aspect.
# RouteDokanTour jumps between distant islands, so keep its projection mobile.
CAMERAS = {
    'EnterCatMario': (7800., 0., 36600., 1600., 38500., 34., 1.65),
    'SideWaveDesert': (7500., -6000., 36000., 0., 40000., 34., 1.6),
    'RouteDokanTour': None,
}


def _shadow_settings(data, stage):
    """Tune the imported course's shadow bias and fixed camera in Switch AAMP v2."""
    # AAMP stores object and parameter offsets in words relative to each entry.
    # Check for shared values before writing into the deduplicated data pool.
    root = 48 + struct.unpack_from('<I', data, 20)[0]
    table, count = struct.unpack_from('<HH', data, root + 8)
    start = root + 4 * table
    target = None
    # A fixed top-down frustum spans Step A, Step B and the goal. The small
    # Z offset keeps the view direction distinct from the Y up vector.
    x, z, y, target_y, far, fov, aspect = CAMERAS[stage] or CAMERAS["EnterCatMario"]
    camera = {
        crc32(b'CameraPos'): (x, y, z + 100.),
        crc32(b'CameraAt'): (x, target_y, z),
        crc32(b'CameraFar'): (far,),
        crc32(b'CameraFovy'): (fov,),
        crc32(b'CameraAspect'): (aspect,),
    }
    fields = {}
    enabled = None
    references = []
    for obj in range(start, start + count * 8, 8):
        name, offset, size = struct.unpack_from('<IHH', data, obj)
        first = obj + offset * 4
        for param in range(first, first + size * 8, 8):
            key, field = struct.unpack_from('<II', data, param)
            value = param + (field & 0xffffff) * 4
            references.append((value, key))
            if field >> 24 == 0 and struct.unpack_from('<I', data, value)[0] == 1:
                enabled = value
            if name == 0xca4c97ab:
                fields[key] = (param, field >> 24, value)
            if name == 0xca4c97ab and key == crc32(b'AddViewDepth') and field >> 24 == 1:
                target = value
    if target is None or sum(pos == target for pos, _ in references) != 1:
        raise ValueError('Missing or shared default shadow bias')
    if CAMERAS[stage] is not None:
        # Repoint the boolean rather than changing the shared zero word.
        switch, kind, _ = fields[crc32(b'IsUsingShadowCamera')]
        if kind != 0 or enabled is None or enabled <= switch:
            raise ValueError('Invalid shadow camera flag')
        data[switch+4:switch+7] = ((enabled-switch)//4).to_bytes(3, 'little')
        for key, values in camera.items():
            _, kind, pos = fields[key]
            if kind != (4 if len(values) == 3 else 1) or any(
                    other != key and loc == pos for loc, other in references):
                raise ValueError('Unexpected shadow camera parameter')
            struct.pack_into('<' + 'f' * len(values), data, pos, *values)
    # RevolverRuinsStage uses 40. The opening stage's 15 causes moving
    # stripes on the slopes and walls of the much larger imported course.
    if struct.unpack_from('<f', data, target)[0] == 15.0:
        struct.pack_into('<f', data, target, 40.0)


def hill_shadows(data, stage="EnterCatMario"):
    """Use world-fixed shadows instead of clipping to the opening diorama."""
    if data[:8] != b'AAMP\x02\x00\x00\x00':
        raise ValueError('Expected Switch AAMP v2 depth shadow settings')
    # PullUpStage leaves this reference empty. Keep the prologue's other
    # shadow settings and preserve the AAMP string pool and relative offsets.
    area = b'graphics_area_info_obj0\0'
    strings = len(data) - int.from_bytes(data[40:44], 'little') - int.from_bytes(data[44:48], 'little')
    if not 48 <= strings <= len(data):
        raise ValueError('Invalid depth shadow string pool')
    result = bytearray(data[:strings] + data[strings:].replace(area, bytes(len(area)), 1))
    _shadow_settings(result, stage)
    return bytes(result)


def goal_color(data):
    """Give the Wii U goal item the Switch default ColorType (-1)."""
    from byml_utf8 import DICT, parse, write, _walk
    version, root = parse(data)
    for kind, body in _walk(root):
        keys = dict(body) if kind == DICT else {}
        if keys.get(b'UnitConfigName') == (0xa0, b'GoalItem') and b'ColorType' not in keys:
            body.append((b'ColorType', (0xd1, 0xffffffff)))
    return write(version, root)


def green_star(switch, destination, archive, library):
    """Add the Switch GoalItem pickup animations to GreenStarGoalItem."""
    import subprocess
    import tempfile
    from pathlib import Path
    from .convert import command, write_archive
    assets = switch / 'ObjectData'
    files = archive(assets / 'GreenStarGoalItem.szs')
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        cmd = command(root, library)
        (root / 'donor.bfres').write_bytes(archive(assets / 'GoalItem.szs')['GoalItem.bfres'])
        (root / 'target.bfres').write_bytes(files['GreenStarGoalItem.bfres'])
        subprocess.run([*cmd, '--merge-anims', 'donor.bfres',
                        'target.bfres', 'merged.bfres'], cwd=root, check=True)
        files['GreenStarGoalItem.bfres'] = (root / 'merged.bfres').read_bytes()
    write_archive(destination / 'ObjectData' / 'GreenStarGoalItem.szs', files, archive)


def preview(converted, switch, destination, archive, library=None, course='EnterCatMario'):
    from .convert import write_archive
    slot = 'Season1OpeningStage'
    stage = converted / course
    assets = switch / 'ObjectData'
    scene = archive(switch / 'StageData' / (slot + '.szs'))
    for part in ('Map', 'Sound'):
        scene[slot + part + '.byml'] = (stage / (course + 'Stage' + part + '.byml')).read_bytes()
    if course == 'ShadowTunnel':
        from .tunnel import apply_tunnel
        apply_tunnel(scene, slot, stage)
    else:
        scene['DepthShadow.bagldptsdw'] = hill_shadows(scene['DepthShadow.bagldptsdw'], course)
    scene['CameraParam.byml'] = (stage / "CameraParam.byml").read_bytes()
    scene[slot + 'Map.byml'] = goal_color(scene[slot + 'Map.byml'])
    destination.mkdir(parents=True, exist_ok=False)
    (destination / 'StageData').mkdir()
    (destination / 'ObjectData').mkdir()
    write_archive(destination / 'StageData' / (slot + '.szs'), scene, archive)
    terrain = archive(assets / 'PullUpStepA.szs')
    for folder in sorted(stage.iterdir()):
        if not folder.is_dir() or folder.name.startswith('Sky'):
            continue
        files = {f.name: f.read_bytes() for f in folder.iterdir()}
        if 'InitExecutor.byml' in files:
            template = terrain
            for suffix, name in [('Shadow', 'PullUpStepAShadow'), ('Water', 'PipePackunJungleStepWater'),
                                 ('MiddleView', 'LavaWorldMiddleView')]:
                if folder.name.endswith(suffix):
                    template = archive(assets / (name + '.szs'))
            files['InitExecutor.byml'] = template['InitExecutor.byml']
            if folder.name.startswith(course + 'Step') and any(k.endswith('.kcl') for k in files):
                for key in ('InitPose', 'InitSensor', 'InitCollision', 'InitCollisionMoveLimit'):
                    if key + '.byml' in terrain:
                        files[key + '.byml'] = terrain[key + '.byml']
        write_archive(destination / 'ObjectData' / (folder.name + '.szs'), files, archive)
    if library:
        green_star(switch, destination, archive, library)
