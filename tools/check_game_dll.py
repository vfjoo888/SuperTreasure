"""Inspect Windows DLL dependencies without loading the game or printing personal paths."""
import argparse
import mmap
import os
from pathlib import Path
import struct
import sys


def imports(path):
    with path.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        def word(offset):
            return struct.unpack_from("<H", data, offset)[0]

        def number(offset):
            return struct.unpack_from("<I", data, offset)[0]

        pe = number(60)
        opt = pe + 24
        if data[:2] != b"MZ" or data[pe:pe+4] != b"PE\0\0" or word(pe+4) != 0x8664 or word(opt) != 0x20b:
            raise ValueError("expected a Windows x64 DLL")
        sections = opt + word(pe+20)

        def offset(rva):
            for i in range(word(pe+6)):
                sec = sections + i * 40
                delta = rva - number(sec+12)
                if 0 <= delta < number(sec+16):
                    return number(sec+20) + delta
            raise ValueError("invalid import address")

        table = number(opt+120)
        if not table:
            return []
        names = []
        start = offset(table)
        for pos in range(start, min(len(data), start + number(opt+124)), 20):
            if not number(pos+12):
                return names
            name = offset(number(pos+12))
            end = data.find(b"\0", name, name+256)
            if end <= name:
                raise ValueError("invalid import name")
            dll = data[name:end].decode("ascii").lower()
            if not dll.isprintable() or any(c in dll for c in "/\\:") or not dll.endswith(".dll"):
                raise ValueError("invalid DLL name")
            names.append(dll)
        raise ValueError("incomplete import table")


def diagnose(root, data, system):
    pending = [data / "game" / "supertreasure_game.dll"]
    seen = set()
    ok = True
    while pending:
        path = pending.pop()
        if path.name in seen:
            continue
        seen.add(path.name)
        if not path.is_file():
            print(path.name, "not found")
            ok = False
            continue
        try:
            deps = imports(path)
        except (OSError, ValueError, struct.error) as error:
            print(path.name, "unreadable or invalid DLL", type(error).__name__)
            ok = False
            continue
        for dll in deps:
            if dll.startswith(("api-ms-", "ext-ms-")):
                continue
            if (root / dll).is_file():
                pending.append(root / dll)
            elif not (system / dll).is_file():
                print(path.name, "needs", dll, "(not found in the install folder or System32)")
                ok = False
    if ok:
        print("No missing imports detected in the checked folders.")
    return ok


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--install", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--data-root", type=Path)
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("Run this check on Windows.")
    sys.exit(0 if diagnose(args.install, args.data_root or args.install / "data",
                           Path(os.environ["SystemRoot"]) / "System32") else 1)
