"""Build the experimental converter from a pinned, trusted local BfresLibrary clone."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

REV = 'e2c5debca60e9b95e0fd220d32886102d65166bf'


def executable(directory):
    return directory / ('Converter.exe' if os.name == 'nt' else 'Converter')


def command(root, library):
    """Run the packaged app in place, including from a read-only AppImage."""
    app = executable(library)
    if app.is_file():
        return [str(app.resolve())]
    if (library / 'Converter.dll').is_file():
        raise ValueError('Incomplete Wii U converter. Rebuild the self-contained package.')
    # Standalone developer tools also accept a pinned source checkout.
    build(root, library)
    return [str(executable(root / 'out').resolve())]


def build(root, library, rid=None):
    rid = rid or ('win-x64' if os.name == 'nt' else 'linux-x64')
    # Export only committed sources and dependencies into a disposable build.
    prefix = ['git', '-C', str(library.resolve())]
    paths = subprocess.check_output(prefix + ['ls-tree', '-r', '--name-only', REV,
                                              'BfresLibrary', 'Libraries/Standard'])
    for name in paths.decode().splitlines():
        if not name.endswith(('.dll', '.cs')):
            continue
        dst = root / name
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(subprocess.check_output(prefix + ['show', REV + ':' + name]))

    def patch(name, old, new):
        path = root / 'BfresLibrary' / name
        text = path.read_text(encoding='utf-8')
        if old not in text:
            raise ValueError(f'Unexpected library source in {name}')
        path.write_text(text.replace(old, new), encoding='utf-8')

    # Avoid BinaryReader.ReadHalf on .NET 8 and a lossy second BNTX write.
    patch('Shared/Core/Extensions/BinaryDataReaderExtensions.cs',
          'self.ReadHalf()', 'ReadHalf(self)')
    patch('Shared/ResFile.cs',
          'bntx = new Syroot.NintenTools.NSW.Bntx.BntxFile(new MemoryStream(mem.ToArray()));'
          '\n\n            mem = new MemoryStream();\n            bntx.Save(mem);', '')
    # The converter passes one already-selected face to the Switch decoder.
    patch('Switch/Texture/Texture.cs', 'Texture.SurfaceDim = SurfaceDim.Dim2D;',
          'Texture.SurfaceDim = textureU.Dim == GX2.GX2SurfaceDim.DimCube ? (SurfaceDim)3 : SurfaceDim.Dim2D;')
    patch('Switch/Texture/Texture.cs', 'TextureData[arrayLevel].ToArray()), arrayLevel,',
          'TextureData[arrayLevel].ToArray()), 0,')
    patch('Switch/Texture/Swizzle/TegraX1Swizzle.cs',
          'MipOffsets[mipLevel]) / texture.ArrayLength', 'MipOffsets[mipLevel])')
    for name in ('Converter.csproj', 'Program.cs'):
        shutil.copyfile(Path(__file__).with_name(name), root / name)
    subprocess.run(['dotnet', 'publish', 'Converter.csproj', '-c', 'Release',
                    '-r', rid, '--self-contained', 'true', '-o', 'out',
                    '-p:DebugType=None', '-clp:ErrorsOnly'], cwd=root, check=True)


def convert_models(content, out, library, stages, archive, swap_byml):
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        cmd = command(root, library)
        src, dst = root / 'input', root / 'verified'
        src.mkdir()
        dst.mkdir()
        targets = {}
        for path in sorted((content / 'ObjectData').glob('*.szs')):
            # AppleDouble metadata keeps the model name and .szs extension.
            if path.name.startswith('._'):
                continue
            stage = next((s for s in stages if s in path.stem), None)
            if not stage:
                continue
            files = archive(path)
            name = path.stem + '.bfres'
            if name not in files:
                continue
            target = out / stage / path.stem
            target.mkdir(exist_ok=True)
            for key, raw in files.items():
                if key.endswith('.byml') and not path.stem.startswith(stage):
                    if not key.isascii() or not all(c.isalnum() or c in '_.-' for c in key):
                        raise ValueError(key)
                    data = swap_byml(raw)
                    if swap_byml(data) != raw:
                        raise ValueError(key)
                    from byml_utf8 import to_utf8
                    (target / key).write_bytes(to_utf8(data)[0])
                elif key != name and not key.endswith(('.byml', '.kcl')):
                    print(f'Unconverted external resource: {key}')
            (src / name).write_bytes(files[name])
            targets[name] = target / name
        if not targets:
            raise ValueError('No Wii U models found')
        subprocess.run([*cmd, str(src), str(dst)], cwd=root, check=True)
        for name, target in targets.items():
            shutil.copyfile(dst / name, target)


def write_archive(path, files, archive):
    """Build little-endian SARC files in the scratch output, without installing them."""
    import struct
    from supertreasure_uw_layouts import yaz0_store

    def hash_name(name):
        h = 0
        for c in name.encode('ascii'):
            h = (h * 101 + c) & 0xffffffff
        return h

    def pad(buf, alignment):
        buf.extend(bytes(-len(buf) % alignment))

    if len(set(map(hash_name, files))) != len(files):
        raise ValueError(f'Unsupported SARC hash collision in {path}')
    nodes, names, data = bytearray(), bytearray(), bytearray()
    for name in sorted(files, key=hash_name):
        pad(data, 8192 if name.endswith('.bfres') else 128)
        nodes.extend(struct.pack('<4I', hash_name(name), 0x1000000 | (len(names) // 4),
                                 len(data), len(data) + len(files[name])))
        names.extend(name.encode('ascii') + b'\0')
        pad(names, 4)
        data.extend(files[name])
    header = bytearray(struct.pack('<4sHHIII4sHHI', b'SARC', 20, 0xfeff, 0, 0,
                                   0x100, b'SFAT', 12, len(files), 101))
    header.extend(nodes + b'SFNT\x08\x00\x00\x00' + names)
    pad(header, 8192)
    struct.pack_into('<II', header, 8, len(header) + len(data), len(header))
    path.write_bytes(yaz0_store(bytes(header + data)))
    if archive(path) != files:
        raise ValueError(f'Failed archive verification for {path}')


def pack_objects(out, stages, archive):
    directory = out / 'ObjectData'
    directory.mkdir()
    for stage in stages:
        for folder in sorted((out / stage).iterdir()):
            if not folder.is_dir():
                continue
            files = {p.name: p.read_bytes() for p in folder.iterdir()}
            write_archive(directory / (folder.name + ".szs"), files, archive)
    print(f"Verified {len(list(directory.glob('*.szs')))} scratch ObjectData archives")


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser(description='Prepare the portable Wii U converter for packaging')
    parser.add_argument('library', type=Path, help='Trusted BfresLibrary Git checkout')
    parser.add_argument('output', type=Path)
    parser.add_argument('--rid', choices=('linux-x64', 'win-x64'))
    args = parser.parse_args()
    if args.output.exists():
        parser.error('Choose a fresh output directory')
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        build(root, args.library, args.rid)
        out = root / 'out'
        (out / 'BfresLibrary-LICENSE.txt').write_bytes(subprocess.check_output(
            ['git', '-C', str(args.library), 'show', REV + ':LICENSE.txt']))
        sdk = Path(shutil.which('dotnet')).resolve().parent
        for name in ('LICENSE.txt', 'ThirdPartyNotices.txt'):
            shutil.copyfile(sdk / name, out / name)
        shutil.copytree(out, args.output)
