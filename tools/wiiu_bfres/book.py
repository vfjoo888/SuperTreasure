"""Build an additive bonus book overlay from converted local courses."""
import shutil
import struct
from byml_utf8 import parse, write, to_utf8
from .convert import write_archive

COURSES = ('EnterCatMario', 'SideWaveDesert', 'ShadowTunnel', 'RouteDokanTour')


def stage_list(base, source):
    def bonus(root):
        seasons = dict(root[1])[b'SeasonList'][1]
        return next(dict(s[1])[b'StageList'][1] for s in seasons if dict(s[1])[b'SeasonId'][1] == 4)

    version, root = parse(base)
    stages = bonus(root)
    ids = [dict(x[1])[b'CourseId'][1] for s in dict(root[1])[b'SeasonList'][1]
           for x in dict(s[1])[b'StageList'][1]]
    if sorted(ids) != list(range(1,149)) or len(stages) != 27:
        raise ValueError('Expected unmodified Switch 1.4.2 stage list')
    imported = bonus(parse(source)[1])
    for entry in stages:
        fields = dict(entry[1])
        page = fields[b'PageId'][1]
        if 22 <= page <= 24:
            if not fields[b'StageName'][1].startswith(b'BonusStage'):
                raise ValueError('Unexpected bonus page')
            fields[b'PageId'] = (0xd1, page+4)
            entry[1][:] = sorted(fields.items())
    for i, name in enumerate(COURSES):
        entry = next(x for x in imported if dict(x[1])[b'StageName'][1] == (name+'Stage').encode())
        fields = dict(entry[1])
        fields.update({b'CourseId': (0xd1,149+i), b'StageId': (0xd1,25+i), b'PageId': (0xd1,22+i),
                       b'OffScreenBubble': (0xd0,0), b'OpenPageNum': (0xd1,0), b'CollectLockNum': (0xd1,0)})
        stages.append((entry[0], sorted(fields.items())))
    return write(version, root)


def combine(switch, content, previews, output, archive, swap_byml):
    output.mkdir(parents=True, exist_ok=False)
    for folder in ('SystemData', 'StageData', 'ObjectData'):
        (output/folder).mkdir()
    path = 'SystemData/StageList.szs'
    listing = archive(switch/path)
    original = archive(content/path)['StageList.byml']
    listing['StageList.byml'] = stage_list(listing['StageList.byml'], to_utf8(swap_byml(original))[0])
    write_archive(output/path, listing, archive)
    for course in COURSES:
        src = previews[course]
        slot = 'Season1OpeningStage'
        scene = archive(src/'StageData'/(slot+'.szs'))
        renamed = {k.replace(slot,course+'Stage'): v for k,v in scene.items()}
        write_archive(output/'StageData'/(course+'Stage.szs'),renamed,archive)
        for obj in (src/'ObjectData').glob('*.szs'):
            dest = output/'ObjectData'/obj.name
            if dest.exists() and dest.read_bytes() != obj.read_bytes():
                raise ValueError('Conflicting object '+obj.name)
            shutil.copyfile(obj,dest)


def _sections(data, order):
    if data[:8] != b'MsgStdBn' or data[12:14] != b'\1\3':
        raise ValueError('Expected UTF-16 MSBT v3')
    pos = 32
    result = {}
    while pos < len(data):
        size = struct.unpack_from(order+'I', data, pos+4)[0]
        result[data[pos:pos+4]] = data[pos+16:pos+16+size]
        pos += (size+31) & ~15
    if list(result) != [b'LBL1', b'TSY1', b'TXT2']:
        raise ValueError('Unsupported stage messages')
    return result


def _messages(parts, order):
    labels, styles, texts = parts.values()
    def u(d, pos):
        return struct.unpack_from(order+'I', d, pos)[0]
    groups = [[] for _ in range(u(labels, 0))]
    entries = {}
    for i, group in enumerate(groups):
        count, pos = struct.unpack_from(order+'II', labels, 4+i*8)
        for _ in range(count):
            end = pos+1+labels[pos]
            name = labels[pos+1:end]
            index = u(labels, end)
            entries[name] = index
            group.append(labels[pos:end+4])
            pos = end+4
    offsets = [u(texts, 4+4*i) for i in range(u(texts, 0))] + [len(texts)]
    return groups, entries, [texts[a:b] for a,b in zip(offsets, offsets[1:])]


def add_messages(base, source, suffix):
    parts = _sections(base, '<')
    groups, labels, texts = _messages(parts, '<')
    _, original, values = _messages(_sections(source, '>'), '>')
    styles = bytearray(parts[b'TSY1'])
    donor = labels[b'SandWorldStage'+suffix]
    for course in COURSES:
        label = course.encode()+b'Stage'+suffix
        if label in labels:
            continue
        text = values[original[label]].decode('utf-16-be')
        if not text.endswith('\0') or '\x0e' in text or '\x0f' in text:
            raise ValueError('Unsupported Wii U course label ' + str(label))
        h = 0
        for c in label:
            h = (h*0x492+c) & 0xffffffff
        groups[h%len(groups)].append(bytes([len(label)])+label+struct.pack('<I', len(texts)))
        texts.append(text.encode('utf-16-le'))
        styles.extend(styles[donor*4:donor*4+4])
    def table(items, group_table):
        header = bytearray(struct.pack('<I',len(items)))
        payload = bytearray()
        start = 4+len(items)*(8 if group_table else 4)
        for item in items:
            if group_table:
                header.extend(struct.pack('<I',len(item)))
                item = b''.join(item)
            header.extend(struct.pack('<I',start+len(payload)))
            payload.extend(item)
        return header+payload
    out = bytearray(base[:32])
    for key, data in zip(parts, [table(groups,True), styles, table(texts,False)]):
        out.extend(struct.pack('<4sI8x',key,len(data)))
        out.extend(data)
        out.extend(b'\xab'*(-len(out)%16))
    struct.pack_into('<I',out,18,len(out))
    return bytes(out)


def messages(switch, content, output, archive):
    sources = {p.parts[-3]:p for p in (content/'LocalizedData').glob('*/MessageData/SystemMessage.szs')}
    for path in (switch/'LocalizedData').glob('*/MessageData/SystemMessage.szs'):
        lang = path.parts[-3]
        match = next((k for k in sources if k[2:] == lang[2:]),None)
        src = sources.get(lang) or sources.get(match) or sources.get('USen') or sources.get('EUen')
        if not src:
            raise ValueError('Missing Wii U language archive for '+lang)
        orig, files = archive(src), archive(path)
        for key, suffix in [('StageName.msbt',b''),('ChallengeMessage.msbt',b'_1')]:
            files[key] = add_messages(files[key],orig[key],suffix)
        dest = output/path.relative_to(switch)
        dest.parent.mkdir(parents=True, exist_ok=True)
        write_archive(dest, files, archive)


def screenshots(switch, content, output, archive, library):
    import subprocess
    import tempfile
    from pathlib import Path
    from .convert import command
    path = 'ObjectData/ScreenShot.szs'
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        cmd = command(root, library)
        original = archive(content/path)
        for course in COURSES:
            name = course+'Stage.gtx'
            (root/name).write_bytes(original[name])
        del original
        files = archive(switch/path)
        (root/'template.bntx').write_bytes(files['SandWorldStage.bntx'])
        subprocess.run([*cmd, '--screenshots','.','template.bntx'],
                       cwd=root,check=True)
        for course in COURSES:
            name = course+'Stage.bntx'
            files[name] = (root/name).read_bytes()
        write_archive(output/path,files,archive)


def build_book(converted, switch, content, output, archive, library, swap_byml):
    import tempfile
    from pathlib import Path
    from .preview import preview, green_star
    with tempfile.TemporaryDirectory() as work:
        previews = {s:Path(work)/s for s in COURSES}
        for course, path in previews.items():
            preview(converted,switch,path,archive,course=course)
        green_star(switch,previews[COURSES[0]],archive,library)
        combine(switch,content,previews,output,archive,swap_byml)
    messages(switch,content,output,archive)
    screenshots(switch,content,output,archive,library)
    from .music import import_music
    import_music(switch,content,output,archive,swap_byml,COURSES)
