# Adapted from Peanuts Native by igawa6 and contributors, MIT. See android/NOTICE.md.
# https://github.com/igawa6/peanuts-native/blob/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/dm/tools/ips.py
"""Bounded IPS, IPS32 and IPSwitch readers for the on-device mod build."""
import re   # PEANUTS: .pchtxt rows
from dataclasses import dataclass


class Error(ValueError):
    pass


@dataclass(frozen=True)
class Record:
    offset: int
    data: bytes   # already expanded: an RLE record becomes `count` copies of `value` here


def _records(buf, off_size, magic, end):
    if buf[:len(magic)] != magic:
        raise Error(f'not an IPS patch (expected {magic!r}, got {bytes(buf[:len(magic)])!r})')
    i = len(magic)
    n = len(buf)
    out = []
    expanded = 0
    while True:
        if buf[i:i + len(end)] == end and i + len(end) <= n:
            return out
        if i + off_size + 2 > n:
            raise Error(f'truncated record at offset {i:#x} (the file has no {end!r} end marker)')
        if len(out) >= 200000: raise Error("too many patch records")
        offset = int.from_bytes(buf[i:i + off_size], 'big')
        i += off_size
        size = int.from_bytes(buf[i:i + 2], 'big')
        i += 2
        if size == 0:
            if i + 3 > n:
                raise Error(f'truncated RLE record at offset {i:#x}')
            count = int.from_bytes(buf[i:i + 2], 'big')
            value = buf[i + 2]
            i += 3
            if count == 0:
                raise Error(f'RLE record at patch offset {offset:#x} has a zero count')
            expanded += count
            if expanded > 32 << 20: raise Error("expanded patch too large")
            out.append(Record(offset, bytes([value]) * count))
        else:
            if i + size > n:
                raise Error(f'record at patch offset {offset:#x} claims {size} bytes, past the end of the file')
            out.append(Record(offset, bytes(buf[i:i + size])))
            i += size


def parse(data):
    """The records of an IPS or IPS32 file (bytes-like), in file order. Error (a ValueError) on anything malformed;
    never partially applied — a caller gets every record or none."""
    buf = bytes(data)
    if buf[:5] == b'IPS32':
        return _records(buf, 4, b'IPS32', b'EEOF')
    if buf[:5] == b'PATCH':
        return _records(buf, 3, b'PATCH', b'EOF')
    raise Error(f"not an IPS or IPS32 patch (starts with {bytes(buf[:5])!r}, expected b'PATCH' or b'IPS32')")


NSO_HEADER = 0x100   # sizeof(NsoHeader): what an exefs patch's offsets count in before the module's image


# PEANUTS begin: .pchtxt patches
# .pchtxt: the emulators' text form of an exefs patch (IPSwitch; yuzu/Eden ips_layer.cpp IPSwitchCompiler, Ryujinx IPSwitchPatcher), which they read from a
# mod's exefs/ folder beside its modules: '@nsobid-<build id>' names the module, '@flag offset_shift <n>' is added to every offset, and rows
# '<offset> <hex bytes>' or '<offset> "<text>"' after '@enabled' are written ('@disabled' ones are not) until '@stop'. '//' and '#' start comments.
_PCHTXT_ROW = re.compile(r'([0-9A-Fa-f]{1,8})\s+(?:"((?:[^"\\]|\\.)*)"|([0-9A-Fa-f]+))\s*(?://.*)?$')   # a comment may follow a row
_PCHTXT_ESC = {'a': b'\a', 'b': b'\b', 'f': b'\f', 'n': b'\n', 'r': b'\r', 't': b'\t', 'v': b'\v', '\\': b'\\', "'": b"'", '"': b'"', '?': b'?'}


def _pchtxt_lines(text):
    for n, raw in enumerate(text.splitlines(), 1):
        line = raw.strip().lstrip('\ufeff').strip()   # a byte order mark: Notepad's UTF-8
        if line and not line.startswith('#') and not line.startswith('//'): yield n, line


def pchtxt_build_id(text):
    """The build ID a .pchtxt names ('@nsobid-<hex>', as written: patch_ips.stem_matches compares it as it does a file name), '' when it has none"""
    target = None
    for n, line in _pchtxt_lines(text):
        if line.startswith('@stop'): break
        if line.startswith('@nsobid-'):
            if target is not None:
                raise Error(f'line {n}: multiple module build IDs in one patch')
            target = line[8:].strip()
    return target or ''


def parse_pchtxt(text):
    """The records of a .pchtxt's enabled rows, in file order, each offset with the file's offset_shift added (so it counts the NSO header as an IPS
    record's does: the shift is 0x100 in a file written with image offsets). Error (a ValueError) on an enabled row or a shift that cannot be read,
    rather than a patch applied in part"""
    shift, on, out = 0, False, []
    for n, line in _pchtxt_lines(text):
        if line.startswith('@stop'): break
        if line.startswith('@flag offset_shift'):
            try: shift = int(line.split()[2], 0)
            except (IndexError, ValueError): raise Error(f'line {n}: offset_shift has no number: {line!r}') from None
        elif line.startswith('@enabled'): on = True
        elif line.startswith('@disabled'): on = False
        elif line.startswith('@') or not on: continue   # @nsobid, other flags; a disabled patch's rows
        else:
            m = _PCHTXT_ROW.match(line)
            if not m or m.group(3) is not None and len(m.group(3)) % 2: raise Error(f'line {n}: not a patch row (<offset> <hex bytes> or <offset> "<text>"): {line!r}')
            if m.group(2) is None: data = bytes.fromhex(m.group(3))
            else: data = re.sub(rb'\\(.)', lambda e: _PCHTXT_ESC.get(e.group(1).decode('latin-1'), e.group(1)), m.group(2).encode('utf-8'))
            offset = int(m.group(1), 16) + shift
            if offset < 0: raise Error(f'line {n}: offset {m.group(1)} with offset_shift {shift:#x} is before the module')
            if len(out) >= 200000: raise Error("too many patch records")
            out.append(Record(offset, data))
    return out
# PEANUTS end
