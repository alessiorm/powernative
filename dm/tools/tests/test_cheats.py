"""The profiles' cheat files (game.tsv cheats rows; dm/games/README.md `cheats`): every one is named after a main build of its profile (game.py Game.cheats) and is
a file a Switch takes too (Atmosphère's parser, docs/reference/cheats.md "The file": only [Name] / {Name} headers and 8-hex-digit words, names under 64 characters,
at most 0x7F cheats and 0x100 words each), and decodes into opcodes the host runs."""
import re
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/games'))
import game  # noqa: E402

# opcode → its length in words, from the first word (docs/reference/cheats.md: the VM), for the opcodes these files may use
def op_len(w, words):
    op = w >> 28
    t = (w >> 24) & 0xF
    if op == 0 or op == 1: return 3 if t != 8 else 4
    if op in (2, 3, 8): return 1 if op != 3 or (w >> 20) & 0xF == 1 else 2
    if op == 4: return 3
    if op == 5: return 2
    if op == 6: return 3
    if op == 7: return 2
    if op == 9: return 1 if (w >> 8) & 0xF == 0 else (3 if t == 8 else 2)
    if op == 0xA: o = (w >> 8) & 0xF; return 2 if o in (2, 4, 5) else 1
    if op == 0xC and t == 0:   # C0TcSo..: register conditional, its operand o: memory + a / reg + a, a static value (two words for T = 8), or none
        o = (w >> 8) & 0xF
        if o in (0, 2): return 2
        if o == 4: return 3 if (w >> 20) & 0xF == 8 else 2
        if o in (1, 3, 5): return 1
    if op == 0xC and t in (1, 2, 3): return 1   # save / restore registers, static registers
    if op == 0xC and t == 4: return 3
    raise ValueError(f'opcode {w:08X} is not one these files use')


def parse(text):
    """[(kind, name, [words])], kind '[' or '{'; ValueError on anything Atmosphère's parser refuses"""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if not s: continue
        m = re.fullmatch(r'([\[{])([^\]}]+)([\]}])(.*)', s)
        if m:
            if (m.group(1) == '[') != (m.group(3) == ']'): raise ValueError(f'line {n}: unbalanced header')
            if len(m.group(2).encode()) >= 0x40: raise ValueError(f'line {n}: name of 64 bytes or more')
            out.append((m.group(1), m.group(2), [])); s = m.group(4).strip()
            if not s: continue
        if not out: raise ValueError(f'line {n}: words before any header')
        for tok in s.split():
            if not re.fullmatch(r'[0-9A-Fa-f]{8}', tok): raise ValueError(f'line {n}: {tok!r} is not a code word (no prose: a Switch refuses the file)')
            out[-1][2].append(int(tok, 16))
    return out


class Files(unittest.TestCase):
    def test_every_profile(self):
        n = 0
        for g in game.all_games():
            for p in g.cheats():
                n += 1
                entries = parse(p.read_text(encoding='utf-8'))
                cheats = [e for e in entries if e[2]]
                self.assertLessEqual(len(cheats), 0x7F, p)
                self.assertLessEqual(sum(e[0] == '{' for e in cheats), 1, f'{p}: one master at most')
                names = [e[1] for e in cheats]
                self.assertEqual(len(names), len(set(names)), f'{p}: duplicate names')
                for kind, name, w in cheats:
                    self.assertLessEqual(len(w), 0x100, name)
                    i = 0
                    while i < len(w): i += op_len(w[i], w[i:])
                    self.assertEqual(i, len(w), f'{name}: the last instruction is cut short')
                # a Switch turns every cheat of a new file on (dmnt_cheats_enabled_by_default) and runs them as one program of at most 0x400 words
                self.assertLessEqual(sum(len(e[2]) for e in cheats), 0x400, f'{p}: all cheats on are over the 0x400 words of one program')
        self.assertGreaterEqual(n, 0)   # the public repository carries no game cheat files

    def test_bad_names_refused(self):
        g = game.load('0400486024DEC000')
        g.rows.append(('cheats', ['cheats/1111111111111111.txt']))
        with self.assertRaisesRegex(ValueError, 'none of the profile'): g.cheats()
        g.rows[-1] = ('cheats', ['../game.tsv'])
        with self.assertRaisesRegex(ValueError, 'profile folder|build ID'): g.cheats()


if __name__ == '__main__':
    unittest.main()
