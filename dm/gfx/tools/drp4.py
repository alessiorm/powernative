"""Shader members of Bandai Namco's version 4 DRP archives.

The on-disk layout and word stream are documented by TooTallNate's MIT-licensed
DRP reader: https://github.com/TooTallNate/switch-tools/blob/main/packages/drp/src/index.ts
"""

import struct
import zlib


HEADER_SIZE = 0x60
SHADER_TYPES = {(0x1000, 0x02), (0x1000, 0x18)}
MASK32 = 0xffffffff
MAX_SHADER = 64 << 20


def signed32(value):
    return ((value + 0x80000000) & MASK32) - 0x80000000


def word_masks(seed):
    state = []
    for _ in range(4):
        seed = signed32(seed * 0x41c64e6d + 0x3039)
        state.append(seed)
    a, b, c, d = state
    carry, index = 0, 0
    while True:
        t = signed32(d ^ (d << 11))
        a, b, c, d = a ^ (a >> 19) ^ t ^ (t >> 8), a, b, c
        yield 0 if index == 7 else (a & 0x7fffffff) ^ carry
        carry = (a << 13) & 0x80000000
        index += 1


def decode_words(data, masks):
    result = bytearray(len(data))
    for index, (word,) in enumerate(struct.iter_unpack('>I', data)):
        struct.pack_into('>I', result, index * 4, word ^ next(masks))
    return result


def shader_members(file):
    """Yield shader members by bounded reads, without inflating unrelated entries."""
    prefix = file.read(2 * HEADER_SIZE)
    if len(prefix) != 2 * HEADER_SIZE:
        return
    seed, = struct.unpack_from('>i', prefix, 0x1c)
    if (seed >> 14) & 0xf != 4:
        return
    masks = word_masks(seed)
    prefix = decode_words(prefix, masks)
    count, = struct.unpack_from('>H', prefix, 0x16)
    if any(prefix[4:0x14]) or not count:
        return

    length = file.seek(0, 2)
    if count > (length - HEADER_SIZE) // HEADER_SIZE:
        raise ValueError('truncated DRP entry table')
    if length % 4:
        raise ValueError('unaligned DRP archive')
    file.seek(2 * HEADER_SIZE)
    offset = HEADER_SIZE
    for index in range(count):
        if offset + HEADER_SIZE > length:
            raise ValueError('truncated DRP entry')
        header = decode_words(file.read(HEADER_SIZE), masks) if index else prefix[HEADER_SIZE:]
        name = bytes(header[:0x40]).split(b'\0', 1)[0].decode('latin-1')
        category, kind, size, flags, parts = struct.unpack_from('>HHIHH', header, 0x40)
        end = offset + size
        if size < HEADER_SIZE or size % 4 or end > length:
            raise ValueError(f'{name}: invalid DRP entry size')
        read_size = 0
        if (category, kind) in SHADER_TYPES:
            part_size, = struct.unpack_from('>I', header, 0x50)
            read_size = (part_size + 3) & ~3
            if parts != 1 or not 4 < part_size <= MAX_SHADER or read_size > size - HEADER_SIZE:
                raise ValueError(f'{name}: invalid DRP shader part')
            part = decode_words(file.read(read_size), masks)
            raw_size, = struct.unpack_from('>I', part)
            if not 4 <= raw_size <= MAX_SHADER:
                raise ValueError(f'{name}: invalid DRP shader inflated size')
            raw = part[4:part_size]
            if flags == 1:
                inflater = zlib.decompressobj()
                raw = inflater.decompress(raw, raw_size + 1)
                if not inflater.eof or len(raw) != raw_size:
                    raise ValueError(f'{name}: invalid DRP shader inflated size')
            elif flags == 0 and raw_size <= len(raw):
                raw = raw[:raw_size]
            else:
                raise ValueError(f'{name}: invalid DRP shader storage')
            if raw[:4] != b'NSNX':
                raise ValueError(f'{name}: missing NSNX shader archive')
            yield name, raw
        offset = end
        if index + 1 < count:
            for _ in range((size - HEADER_SIZE - read_size) // 4):
                next(masks)
            file.seek(end)
