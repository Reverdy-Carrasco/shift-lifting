#!/usr/bin/env python3
"""Chasseur de callers : scan LDP32 vers une VMA cible dans tout le code.

Usage:
  hunt.py <os.ldr> <vma_hex>              # tous callers LDP32 vers VMA
  hunt.py <os.ldr> --string <chaîne>      # localise string + chasse ses callers
  hunt.py <os.ldr> --zone <lo>-<hi>       # liste toutes constantes chargées dans la zone

Les blocs CODE scannés (vérifiés OS 1.7.3+0) :
  0x11a00000..0x11a0c000   (L1 audio driver)
  0x8c03d002..0x8c0e4236   (SysCore)
  0x8d4e4234..0x8d518598   (SD2 / Clips)
  0x8f002fac..0x8f021280   (audio / audio_clipboard)
  0x8fc21280..0x8fccdd38   (tape / FX / MTP)
"""
import sys, struct, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ldrmem

CODE_ZONES = [
    (0x11a00000, 0x11a0c000),
    (0x8c03d002, 0x8c0e4236),
    (0x8d4e4234, 0x8d518598),
    (0x8f002fac, 0x8f021280),
    (0x8fc21280, 0x8fccdd38),
]


def code_slices(D, blocks):
    out = []
    for b in blocks:
        if b['fill'] or not b['payload']: continue
        for z0, z1 in CODE_ZONES:
            if b['addr'] < z1 and b['addr'] + b['payload'] > z0:
                s0 = max(b['addr'], z0); s1 = min(b['addr'] + b['payload'], z1)
                fs = b['data_off'] + (s0 - b['addr']); fe = b['data_off'] + (s1 - b['addr'])
                out.append((fs, fe, s0))
    return out


def ldp32_callers(D, blocks, target):
    """Retourne liste de (vma_instr, prefix_byte, reg_byte) pour toutes LDP32 → target."""
    H = (target >> 16) & 0xFFFF
    L = target & 0xFFFF
    needle = struct.pack('<HH', H, L)
    hits = []
    for fs, fe, vstart in code_slices(D, blocks):
        off = 0
        while True:
            i = D.find(needle, fs + off, fe)
            if i < 0: break
            if i - 2 >= fs:
                ph = D[i - 1]
                if ph in (0xD8, 0xD9, 0xDA, 0xDB):
                    vma = vstart + (i - fs - 2)
                    hits.append((vma, ph, D[i - 2]))
            off = (i - fs) + 1
    return hits


def ldp32_scan_zone(D, blocks, lo, hi):
    """Liste toutes les imm32 dans [lo,hi] chargées par un LDP32 du code."""
    by_imm = {}
    for fs, fe, vstart in code_slices(D, blocks):
        i = fs
        while i + 6 <= fe:
            if D[i + 1] in (0xD8, 0xD9, 0xDA, 0xDB):
                H = struct.unpack_from('<H', D, i + 2)[0]
                L = struct.unpack_from('<H', D, i + 4)[0]
                imm = (H << 16) | L
                if lo <= imm <= hi:
                    by_imm.setdefault(imm, []).append(vstart + (i - fs))
            i += 2
    return by_imm


def find_string_vma(D, blocks, s):
    """Localise la 1re occurrence d'une chaîne (match substring, pas de NUL terminal requis)."""
    off = D.find(s.encode())
    if off < 0: return (None, None)
    return (off, ldrmem.f2v(blocks, off))


def main():
    path = sys.argv[1]
    D = open(path, 'rb').read()
    blocks = ldrmem.parse_blocks(D)

    if sys.argv[2] == '--string':
        s = sys.argv[3]
        foff, vma = find_string_vma(D, blocks, s)
        if vma is None: print(f"string introuvable: {s!r}"); sys.exit(1)
        print(f"string {s!r}")
        print(f"  file 0x{foff:06x}  VMA 0x{vma:08x}")
        hits = ldp32_callers(D, blocks, vma)
        print(f"  {len(hits)} LDP32 callers:")
        for v, p, r in hits:
            k = 'P' if p in (0xDA, 0xDB) else 'R'
            print(f"    0x{v:08x}  LDP32 {k}{r & 7}")
    elif sys.argv[2] == '--zone':
        lo_s, hi_s = sys.argv[3].split('-')
        lo, hi = int(lo_s, 0), int(hi_s, 0)
        d = ldp32_scan_zone(D, blocks, lo, hi)
        for imm in sorted(d):
            print(f"  0x{imm:08x}  : {len(d[imm])} loads")
    else:
        vma = int(sys.argv[2], 16)
        hits = ldp32_callers(D, blocks, vma)
        print(f"VMA 0x{vma:08x} : {len(hits)} LDP32 callers")
        for v, p, r in hits:
            k = 'P' if p in (0xDA, 0xDB) else 'R'
            print(f"  0x{v:08x}  LDP32 {k}{r & 7}")


if __name__ == '__main__':
    main()
