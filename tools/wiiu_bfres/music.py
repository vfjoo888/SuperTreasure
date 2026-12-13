"""Add the four Wii U course streams to Captain Toad's Switch sound archive."""
import struct
from byml_utf8 import parse, write, to_utf8
from .convert import write_archive


def u(data, offset):
    return struct.unpack_from('<I', data, offset)[0]


def put(data, offset, value):
    struct.pack_into('<I', data, offset, value)


def pad(data, alignment):
    data.extend(bytes(-len(data) % alignment))


def stream(src, template):
    """Reuse the Switch stereo DSP layout. ADPCM payload bytes have no endianness."""
    if (src[:8] != b'FSTM\xfe\xff\0@' or template[:8] != b'FSTM\xff\xfe@\0'
            or src[96:100] != template[96:100] or src[96:100] != b'\x02\x01\x02\0'
            or src[164:200] != bytes.fromhex('000000024102000000000014410200000000001c03000000000000100300000000000036')
            or u(template,92) != 104 or u(template,176) != 2):
        raise ValueError('Expected stereo DSP course music')
    def be(p):
        return struct.unpack_from('>I', src, p)[0]
    seek, data = be(36), be(48)
    if (seek != 320 or src[seek:seek+4] != b'SEEK' or src[data:data+4] != b'DATA'
            or data + be(52) != len(src) or be(40) != data-seek):
        raise ValueError('Unexpected stream boundaries')
    dst = bytearray(template[:320])
    for p in (12, 40, 48, 52, *range(100,144,4)):
        put(dst,p,be(p))
    put(dst,164,be(104))
    put(dst,168,be(108))
    put(dst,172,0)
    # Two 46-byte DSP contexts contain coefficients and loop history.
    dst[212:304] = struct.pack('<46H', *struct.unpack_from('>46H',src,200))
    dst.extend(b'SEEK'+struct.pack('<I',data-seek))
    # Both versions store the seek history in the same byte order.
    dst.extend(src[seek+8:data])
    dst.extend(b'DATA'+struct.pack('<I',len(src)-data)+src[data+8:])
    return dst


def sound_strings(src, additions):
    tab = 8+u(src,12)
    tree = 8+u(src,20)
    count = u(src,tab)
    labels = []
    for i in range(count):
        pos = tab+4+12*i
        start = tab+u(src,pos+4)
        labels.append(src[start:start+u(src,pos+8)])
    ids = {}
    for i in range(u(src,tree+4)):
        pos = tree+8+i*20
        if u(src,pos)&1:
            ids[u(src,pos+12)] = u(src,pos+16)
    for name, sound_id in additions:
        ids[len(labels)] = 0x01000000 | sound_id
        labels.append(name.encode()+b'\0')
    if len(set(labels)) != len(labels) or len(ids) != len(labels):
        raise ValueError('Duplicate or incomplete sound names')
    # Binary Patricia tree. Each branch tests one bit, most significant first.
    nodes = []
    def build(indices, bit=0):
        if len(indices)==1:
            i = indices[0]
            nodes.append(struct.pack('<HHiiII',1,65535,-1,-1,i,ids[i]))
        else:
            while True:
                left, right = [], []
                for i in indices:
                    (right if labels[i][bit//8] & (128 >> (bit%8)) else left).append(i)
                if left and right:
                    break
                bit += 1
            a, b = build(left,bit+1),build(right,bit+1)
            nodes.append(struct.pack('<HHIIii',0,bit,a,b,-1,-1))
        return len(nodes)-1
    root = build(list(range(len(labels))))
    dst = bytearray(src[:tab])+struct.pack('<I',len(labels))
    offset = 4+12*len(labels)
    for label in labels:
        dst.extend(struct.pack('<III',0x1f01,offset,len(label)))
        offset += len(label)
    dst.extend(b''.join(labels))
    pad(dst,4)
    put(dst,20,len(dst)-8)
    dst.extend(struct.pack('<II',root,len(nodes))+b''.join(nodes))
    pad(dst,32)
    put(dst,4,len(dst))
    return dst


def sound_archive(src, tracks):
    if src[:12] != b'FSAR\xff\xfe@\x00\x00\x05\x02\x00':
        raise ValueError('Expected Switch BgmData.bfsar 2.5')
    info, end = u(src,36), u(src,48)
    block = src[info:end]
    positions = [8+u(block,12+8*i) for i in range(8)] + [len(block)]
    if not (positions == sorted(positions) and u(block,positions[0])==95 and u(block,positions[6])==69):
        raise ValueError('Unexpected BGM table layout')
    names = sound_strings(src[64:info],[(name,95+i) for i,(name,_,_) in enumerate(tracks)])
    first_label = u(src,88)
    dst = bytearray(block[:positions[0]])
    for i,(start,stop) in enumerate(zip(positions,positions[1:])):
        put(dst,12+i*8,len(dst)-8)
        if i not in (0,6):
            dst.extend(block[start:stop])
            continue
        count = u(block,start)
        offsets = [start+u(block,start+8+j*8) for j in range(count)]+[stop]
        entries = [block[a:b] for a,b in zip(offsets,offsets[1:])]
        for j,(_,path,volume) in enumerate(tracks):
            if i==0:
                record = bytearray(entries[34])  # stereo Book04 stream, PLAYER_BGM
                if u(record,24)!=34 or u(record,0)!=46 or len(record)!=156:
                    raise ValueError('Unexpected stream descriptor')
                put(record,0,69+j)
                put(record,24,first_label+j)
                record[8] = volume
            else:
                record = bytearray(struct.pack('<III',0x220d,12,0)+b'stream/'+path.encode()+b'\0')
                pad(record,4)
            entries.append(record)
        dst.extend(struct.pack('<I',len(entries)))
        offset = 4+8*len(entries)
        for record in entries:
            dst.extend(struct.pack('<II',u(block,start+4),offset))
            offset += len(record)
        dst.extend(b''.join(entries))
    pad(dst,32)
    put(dst,4,len(dst))
    result = bytearray(src[:64])+names+dst+src[end:]
    for p,v in [(12,len(result)),(28,len(names)),(36,64+len(names)),(40,len(dst)),(48,64+len(names)+len(dst))]:
        put(result,p,v)
    return result


def import_music(switch, content, output, archive, swap_byml, courses):
    src, base, out = (root/'SoundData' for root in (content,switch,output))
    db = archive(base/'BgmDataBase.szs')
    key = 'BgmStageInfoList.byml'
    version, root = parse(db[key])
    stages = dict(root[1])[b'StageInfoList'][1]
    _, source = parse(to_utf8(swap_byml(archive(src/'BgmDataBase.szs')[key]))[0])
    rows = {dict(row[1])[b'Name'][1]:row for row in dict(source[1])[b'StageInfoList'][1]}
    template = (base/'stream/Kp_bgm_Book04.nk.32.dspadpcm.bfstm').read_bytes()
    volumes = {'RcField02':84,'RcDesert':93,'RcChika':110,'RcDashPanel':107}
    tracks = []
    (out/'stream').mkdir(parents=True,exist_ok=True)
    for course in courses:
        row = rows[(course+'Stage').encode()]
        play = dict(row[1])[b'StagePlayInfo'][1][0]
        name = dict(play[1])[b'ResourceName'][1].decode('ascii')
        short = name.removeprefix('Stm_Kp_bgm_')
        volume = volumes[short]
        if name.encode()+b'\0' not in db['BgmResourceInfoList.byml']:
            raise ValueError('Missing Switch BGM resource '+name)
        path, = (src/'stream').glob('Kp_bgm_'+short+'.*.bfstm')
        (out/'stream'/path.name).write_bytes(stream(path.read_bytes(),template))
        stages.append(row)
        tracks.append((name,path.name,volume))
    db[key] = write(version,root)
    write_archive(out/'BgmDataBase.szs',db,archive)
    (out/'BgmData.bfsar').write_bytes(sound_archive((base/'BgmData.bfsar').read_bytes(),tracks))
