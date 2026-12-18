#!/usr/bin/env python3
"""Put every module Commandos runs at its fixed VA, in work/rebased/.

COMANDOS.EXE (Pyro Studios, 1998, MSVC) is the only lifted module, and it
stays at its linked base, 0x00400000, so nothing is relocated. The step is
kept (and named) as in discworld-recomp and shogo-recomp: it is where byte
patches go, and catalog.py and run_lift.py read MODULES from here.
mss32.dll (Miles Sound System) is not lifted: the 32-bit host loads it
natively from the game folder.

    py -3 tools/rebase.py            # game/ -> work/rebased/
"""
import hashlib
import os
import sys
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# module -> base. Keep in step with src/runtime/host.c.
MODULES = {
    'Comandos.exe': 0x00400000,   # linked base: unchanged
}
# The exes this project has been run with, by sha256. It was made with the
# 1998 Win95 retail CD (EIDOS). Other versions need the addresses in
# run_lift.py, extra-entries.json and host.c checked.
KNOWN = {'Comandos.exe': {
    'd4d0c4d62726e80a58607a169423bbb836c19e68b75052c6981824969f02c633':
        'the 1998 Win95 retail CD (EIDOS), COMANDOS\\Comandos.exe, linked 1998-07-31',
    '1c175899c022de70710c34bc6300f46097fb60145a96dca89593d2123a3a2b4a': 'the 1998 European CD',
    '349fab97a81f0e1403adaac410d38a08b0bb92f8399405715e6e0c640a2d0dd7':
        'the 2009 release, as GOG sells it (installer 1.1, build 23145)',
}}
# Byte patches applied to the images, before lifting: (module, VA, the
# original bytes, the new ones). Each is checked against the original.
PATCHES = []


def rebase(raw, base):
    """The file's bytes with every HIGHLOW fixup applied for `base`."""
    pe = pefile.PE(data=raw)
    data = bytearray(pe.__data__)
    delta = (base - pe.OPTIONAL_HEADER.ImageBase) & 0xFFFFFFFF
    if delta:
        if not hasattr(pe, 'DIRECTORY_ENTRY_BASERELOC'):
            sys.exit('no relocations, cannot move to 0x%08X' % base)
        for blk in pe.DIRECTORY_ENTRY_BASERELOC:
            for e in blk.entries:
                if e.type == 3:                         # IMAGE_REL_BASED_HIGHLOW
                    off = pe.get_offset_from_rva(e.rva)
                    v = int.from_bytes(data[off:off + 4], 'little')
                    data[off:off + 4] = ((v + delta) & 0xFFFFFFFF).to_bytes(4, 'little')
                elif e.type != 0:
                    sys.exit('relocation type %d not handled' % e.type)
        off = pe.OPTIONAL_HEADER.get_file_offset() + 28  # ImageBase
        data[off:off + 4] = base.to_bytes(4, 'little')
    return bytes(data)


def find(game, name):
    for f in os.listdir(game):
        if f.lower() == name.lower():
            return os.path.join(game, f)
    sys.exit('%s not found in %s' % (name, game))


def main():
    game = os.path.join(ROOT, 'game')
    out = os.path.join(ROOT, 'work', 'rebased')
    os.makedirs(out, exist_ok=True)
    for name, base in MODULES.items():
        raw = open(find(game, name), 'rb').read()
        digest = hashlib.sha256(raw).hexdigest()
        known = KNOWN.get(name, {})
        if known and digest not in known:
            print('warning: %s is not an exe this project knows (sha256 %s); addresses may differ' % (name, digest))
        elif known:
            print('%s: %s' % (name, known[digest]))
        img = bytearray(rebase(raw, base))
        pe = pefile.PE(data=bytes(img))
        for mod, va, old, new in PATCHES:
            if mod != name:
                continue
            off = pe.get_offset_from_rva(va - base)
            if img[off:off + len(old)] != old:
                sys.exit('%s 0x%08X: expected %s, found %s' % (mod, va, old.hex(), img[off:off + len(old)].hex()))
            img[off:off + len(new)] = new
        open(os.path.join(out, name), 'wb').write(img)
        size = pefile.PE(data=bytes(img)).OPTIONAL_HEADER.SizeOfImage
        print('%-14s 0x%08X-0x%08X' % (name, base, base + size))


if __name__ == '__main__':
    main()
