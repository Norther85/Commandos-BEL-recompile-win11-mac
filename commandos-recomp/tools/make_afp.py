#!/usr/bin/env python3
"""Recreate the Commandos CD's .AFP decoy files from the raw disc image.

The retail CD's copy protection: four root files (BBVN, BTBW, ETAO, TBTP.AFP)
whose ISO9660 entries claim about 697 MB, more than the data track holds.
Their extents run past the data track and the two CD-audio tracks into the
second data track (track 4), and the exe reads single bytes there
(fseek far into the file, then a read compared with a known value). An ISO
copy of track 1 has no track 4, so it fails; the real CD, or a full .bin/.cue,
passes.

This writes each decoy as an NTFS sparse file of its full ISO size, with only
the sectors that fall in track 4 filled in from the .bin (MODE1 user data),
so a read anywhere the exe looks returns exactly what the CD drive would. The
rest are holes and take no disk space. CONFIG.AFP (116 bytes, wholly in
track 4) is written too.

    py -3 tools/make_afp.py <image.bin> <track01.iso> <out dir>
"""
import os
import struct
import subprocess
import sys

SECTOR_RAW, SECTOR = 2352, 2048
TRACK4_LBA = 341850          # the .cue: TRACK 04 MODE1/2352, INDEX 01 75:58:00


def root_entries(iso):
    with open(iso, 'rb') as f:
        f.seek(16 * SECTOR)
        pvd = f.read(SECTOR)
        lba, size = struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0]
        f.seek(lba * SECTOR)
        root = f.read(size)
    i = 0
    while i < len(root):
        n = root[i]
        if n == 0:
            i = (i // SECTOR + 1) * SECTOR
            continue
        lba, size = struct.unpack_from('<I', root, i + 2)[0], struct.unpack_from('<I', root, i + 10)[0]
        name = root[i + 33:i + 33 + root[i + 32]].decode('latin-1').split(';')[0]
        yield name, lba, size
        i += n


def main():
    binf, iso, out = sys.argv[1:4]
    total = os.path.getsize(binf) // SECTOR_RAW
    with open(binf, 'rb') as b:
        for name, lba, size in root_entries(iso):
            if not name.upper().endswith('.AFP'):
                continue
            path = os.path.join(out, name)
            if os.path.exists(path):
                os.remove(path)
            open(path, 'wb').close()
            # Mark sparse before any data goes in, so the gaps are holes.
            subprocess.run(['fsutil', 'sparse', 'setflag', path], check=True, stdout=subprocess.DEVNULL)
            sectors = (size + SECTOR - 1) // SECTOR
            written = 0
            with open(path, 'r+b') as f:
                for k in range(sectors):
                    sec = lba + k
                    if sec < TRACK4_LBA or sec >= total:
                        continue               # audio, the gap, or past the image: never read
                    b.seek(sec * SECTOR_RAW)
                    raw = b.read(SECTOR_RAW)
                    data = raw[16:16 + SECTOR]
                    off = k * SECTOR
                    data = data[:max(0, min(SECTOR, size - off))]
                    f.seek(off)
                    f.write(data)
                    written += len(data)
                f.truncate(size)
            print('%-12s %13s bytes, %9s of them from track 4' % (name, format(size, ','), format(written, ',')))


if __name__ == '__main__':
    main()
