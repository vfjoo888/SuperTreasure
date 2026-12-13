"""Install the four Bonus courses from an extracted Captain Toad Wii U dump."""
import argparse
import os
import signal
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from wiiu_stages import STAGES, archive, convert, swap_byml
from wiiu_bfres.convert import build, convert_models, executable
from wiiu_bfres.book import build_book

MARKER = 'supertreasure-wiiu-v1.txt'


def progress(value, message):
    print(f'progress {value} {message}', flush=True)


def install(data, dump, library):
    content = dump / 'content' if (dump / 'content').is_dir() else dump
    switch = data / 'extract/romfs'
    if not (switch / 'SystemData/StageList.szs').is_file():
        raise ValueError('Set up the Switch game first.')
    for stage in STAGES:
        for part in ('Map', 'Design', 'Sound'):
            name = f'{stage}Stage{part}1.szs'
            if not (content / 'StageData' / name).is_file():
                raise ValueError(f'Select the extracted Wii U game or its content folder. Missing {name}')
    target = data / 'mods/WiiU'
    if (data / 'mods/-WiiU').exists():
        raise ValueError('Enable the existing WiiU mod first.')
    if target.is_symlink() or target.exists():
        raise ValueError('mods/WiiU already exists. Import stopped to protect the existing files.')
    with tempfile.TemporaryDirectory(prefix='wiiu-import-', dir=data) as tmp:
        work = Path(tmp)
        progress(.05, 'Preparing Wii U converter')
        if not executable(library).is_file():
            if not (library / '.git').exists():
                raise ValueError('Missing Wii U converter. See tools/wiiu_bfres/README.md.')
            build(work, library)
            library = work / 'out'
        converted = work / 'converted'
        progress(.12, 'Converting four Wii U courses')
        convert(content, converted)
        progress(.3, 'Converting models and textures')
        convert_models(content, converted, library, STAGES, archive, swap_byml)
        progress(.65, 'Building Bonus pages, previews and music')
        mod = work / 'WiiU'
        output = mod / 'romfs'
        build_book(converted, switch, content, output, archive, library, swap_byml)
        for stage in STAGES:
            if stage + 'StageMap.byml' not in archive(output / 'StageData' / (stage + 'Stage.szs')):
                raise ValueError('Incomplete stage ' + stage)
        if len(list((output / 'SoundData/stream').glob('*.bfstm'))) != 4:
            raise ValueError('Incomplete Wii U soundtrack')
        (mod / MARKER).write_text('\n'.join(STAGES), encoding='ascii')
        progress(.95, 'Backing up saves and installing Bonus courses')
        backup = data / 'backups/pre-wiiu'
        if (data / 'user').is_dir() and not backup.exists():
            shutil.copytree(data / 'user', work / 'user')
            backup.parent.mkdir(exist_ok=True)
            (work / 'user').rename(backup)
        target.parent.mkdir(exist_ok=True)
        mod.rename(target)
    progress(1, 'Installed four Wii U courses in Bonus')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root', required=True, type=Path)
    parser.add_argument('--dump', required=True, type=Path)
    tools = Path(__file__).resolve().parent
    library = tools / 'wiiu-converter'
    if not library.exists() and (tools / 'wiiu_bfres/Converter.csproj').is_file():
        library = tools.parent / 'build/wiiu-converter' / ('win-x64' if os.name == 'nt' else 'linux-x64')
        if not library.exists():
            library = tools.parent / 'build/bfres6'
    parser.add_argument('--bfres-library', type=Path,
                        default=library)
    args = parser.parse_args()

    def cancel(*_):
        raise SystemExit(2)

    signal.signal(signal.SIGTERM, cancel)
    try:
        install(args.data_root.resolve(), args.dump.resolve(), args.bfres_library.resolve())
    except Exception as exc:
        print(f'error: {exc}', flush=True)
        sys.exit(1)
