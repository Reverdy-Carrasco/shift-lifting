#!/usr/bin/env python3
"""Mini-désassembleur Blackfin+ ciblé pour chasser callers et décoder flow.

Encodings supportés (vérifiés sur os.ldr 1.7.3+0 stock) :
  LDP32 Rx = imm32  : 6 octets  [reg 0xD8|0xD9 H_lo H_hi L_lo L_hi]  imm=(H<<16)|L
  LDP32 Px = imm32  : 6 octets  [reg 0xDA|0xDB H_lo H_hi L_lo L_hi]  idem
  CALL abs32        : 8 octets  [00 de H_lo H_hi L_lo L_hi 00 00]    target=(H<<16)|L
  LINK imm          : 4 octets  [imm_lo 0xE8 imm_hi 0x00]
  UNLINK            : 2 octets  [01 E8]           (+ 2 octets padding 00 00)
  RTS               : 2 octets  [10 00]
  Rn = imm7         : 2 octets  [imm7, 0x60|n]    LDI short, sign-ext
  CALL/JUMP.L pcrel : 4 octets  [hw1 0xE2|0xE3]   hw1 = low 16 bits du pcrel 25-bit

Non supportés : alu2op, loads/stores mémoire, moves inter-registres.
Suffisant pour cartographier callers, voir constants chargées, suivre call graph.
"""
import sys, struct

def disasm_one(buf, i, vma):
    """Décode une instruction à buf[i]. Retourne (consumed_bytes, label)."""
    if i + 2 > len(buf):
        return (0, None)
    # CALL abs32 Blackfin+ : 00 de ...
    if i + 8 <= len(buf) and buf[i] == 0x00 and buf[i+1] == 0xDE:
        H = struct.unpack_from('<H', buf, i+2)[0]
        L = struct.unpack_from('<H', buf, i+4)[0]
        return (8, f"CALL  0x{(H<<16)|L:08x}")
    # LDP32 (R/P reg) : prefix D8/D9 (Rx) ou DA/DB (Px)
    if i + 6 <= len(buf) and buf[i+1] in (0xD8, 0xD9, 0xDA, 0xDB):
        H = struct.unpack_from('<H', buf, i+2)[0]
        L = struct.unpack_from('<H', buf, i+4)[0]
        imm = (H << 16) | L
        k = 'P' if buf[i+1] in (0xDA, 0xDB) else 'R'
        return (6, f"LDP32 {k}{buf[i] & 7} = 0x{imm:08x}")
    hw = struct.unpack_from('<H', buf, i)[0]
    # LDI short imm7
    if 0x6000 <= hw <= 0x67FF:
        reg = (hw >> 8) & 7
        imm = hw & 0xFF
        if imm & 0x80: imm -= 0x100
        return (2, f"R{reg} = {imm}")
    # UNLINK (opcode 0xE801 — 16-bit)
    if hw == 0xE801:
        return (2, "UNLINK")
    # RTS
    if hw == 0x0010:
        return (2, "RTS")
    # LINK imm (32-bit instruction : 0xE800 + imm encoded on 32 bits)
    if (hw & 0xFF00) == 0xE800 and hw != 0xE801:
        if i + 4 <= len(buf):
            imm = struct.unpack_from('<H', buf, i+2)[0]
            return (4, f"LINK 0x{imm:04x}")
    # pcrel CALL (E300-E3FF) / JUMP.L (E200-E2FF)
    if 0xE200 <= hw <= 0xE3FF and i + 4 <= len(buf):
        hw2 = struct.unpack_from('<H', buf, i+2)[0]
        off25 = ((hw & 0xFF) << 16) | hw2
        if off25 & 0x800000: off25 -= 0x1000000
        tgt = vma + off25 * 2
        kind = 'JUMP.L' if (hw & 0x0100) == 0 else 'CALL'
        return (4, f"{kind}.pcrel -> 0x{tgt:08x}")
    # 32-bit générique non décodé
    if hw & 0x8000 and i + 4 <= len(buf):
        hw2 = struct.unpack_from('<H', buf, i+2)[0]
        return (4, f"?32 {hw:04x} {hw2:04x}")
    return (2, f"?16 {hw:04x}")


def disasm(buf, vma_start, max_bytes=None):
    """Désassemble buf comme s'il était chargé à vma_start.
    Retourne liste de (vma, bytes_hex, label)."""
    out = []
    i = 0
    end = min(len(buf), max_bytes) if max_bytes else len(buf)
    while i < end - 1:
        n, lbl = disasm_one(buf, i, vma_start + i)
        if n == 0: break
        h = ' '.join(f'{b:02x}' for b in buf[i:i+n])
        out.append((vma_start + i, h, lbl))
        i += n
    return out


if __name__ == '__main__':
    # Usage: dis.py <os.ldr> <vma_hex> [nbytes]
    import os
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import ldrmem
    D = open(sys.argv[1], 'rb').read()
    blocks = ldrmem.parse_blocks(D)
    vma = int(sys.argv[2], 16)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 64
    off = ldrmem.v2f(blocks, vma)
    if off is None:
        print(f"VMA 0x{vma:08x} hors bloc data"); sys.exit(1)
    for v, h, l in disasm(D[off:off+n], vma, n):
        print(f"  0x{v:08x}  {h:20s}  {l}")
