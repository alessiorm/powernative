"""Lossless APK transport for the two largest TSV files. See ProfileTables.java."""
import re
import struct
import sys
import zipfile
from pathlib import Path

MAP = re.compile(rb'([^\t]+)\t(0|[1-9][0-9]{0,8})\t([^\t]+)\t([0-9a-f]{16})\t(.*)\n')
PAIR = re.compile(rb'([0-9a-f]{16})\t([0-9a-f]{16})\n')


def encode(src, dst, pairs):
    dst.write(b'BNT1')
    previous = b''
    label = None
    index = -1
    for line in src:
        m = (PAIR if pairs else MAP).fullmatch(line)
        if not m:
            dst.write(struct.pack('>BI', 0, len(line)))
            dst.write(line)
        elif pairs:
            dst.write(b'\x01' + bytes.fromhex((m[1] + m[2]).decode("ascii")))
        else:
            current = (m[1], m[3])
            if current != label or int(m[2]) != index + 1:
                dst.write(struct.pack('>BIII', 2, int(m[2]), len(m[1]), len(m[3])))
                dst.write(m[1] + m[3])
                label = current
            index = int(m[2])
            source = m[5]
            prefix = 0
            limit = min(len(previous), len(source), 255)
            while prefix < limit and previous[prefix] == source[prefix]:
                prefix += 1
            rest = source[prefix:]
            dst.write(b'\x03' + bytes.fromhex(m[4].decode("ascii")) + struct.pack('>BI', prefix, len(rest)))
            dst.write(rest)
            previous = source
    dst.write(b'\xff')


def compact(source, output):
    with zipfile.ZipFile(source) as src, zipfile.ZipFile(output, 'w') as dst:
        for entry in src.infolist():
            name = entry.filename
            table = name.startswith('dm/games/') and Path(name).name in ('shader_map.tsv', 'shader_pairs.tsv')
            info = zipfile.ZipInfo(name + ('.bnt' if table else ''), entry.date_time)
            info.compress_type = zipfile.ZIP_DEFLATED
            with src.open(entry) as inp, dst.open(info, 'w') as out:
                if table: encode(inp, out, name.endswith('pairs.tsv'))
                else: out.write(inp.read())


if __name__ == '__main__':
    compact(*sys.argv[1:])
