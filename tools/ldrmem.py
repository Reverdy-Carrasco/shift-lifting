#!/usr/bin/env python3
"""Parser LDR Blackfin+ correct (format de fill_to_data.py)."""
import struct, sys
SIG = 0xAD
FILL_BIT = 0x100
FINAL_BIT = 0x8000

def parse_blocks(D):
    out=[]; off=0
    while off+16<=len(D):
        code,addr,cnt,arg=struct.unpack_from('<IIII',D,off)
        if code>>24 != SIG:
            raise ValueError(f"signature invalide @0x{off:x}")
        fill = bool(code & FILL_BIT)
        out.append(dict(hdr=off, code=code, addr=addr, cnt=cnt, arg=arg,
                        fill=fill, data_off=off+16,
                        payload=0 if fill else cnt))
        off += 16 + (0 if fill else cnt)
        if code & FINAL_BIT: break
    return out

def v2f(blocks, vma):
    """Retourne file offset pour une VMA (dans un bloc data non-FILL)."""
    for b in blocks:
        if not b['fill'] and b['payload'] and b['addr'] <= vma < b['addr']+b['payload']:
            return b['data_off'] + (vma - b['addr'])
    return None

def f2v(blocks, file_off):
    """File offset -> VMA (dans la zone data du bloc qui le contient)."""
    for b in blocks:
        if not b['fill'] and b['payload'] and b['data_off'] <= file_off < b['data_off']+b['payload']:
            return b['addr'] + (file_off - b['data_off'])
    return None

def read_bytes(D, blocks, vma, n):
    off = v2f(blocks, vma)
    if off is None: return None
    return bytes(D[off:off+n])

def build_image(D, blocks):
    """Image mémoire contigue {vma: bytes} pour chaque bloc data."""
    return [(b['addr'], bytes(D[b['data_off']:b['data_off']+b['payload']])) for b in blocks if not b['fill'] and b['payload']]

if __name__ == '__main__':
    D = open(sys.argv[1],'rb').read()
    blocks = parse_blocks(D)
    print(f"blocks: {len(blocks)}")
    data = [b for b in blocks if not b['fill'] and b['payload']]
    fill = [b for b in blocks if b['fill']]
    print(f"  data: {len(data)}   fill: {len(fill)}")
    # résumé des plages VMA data, triées par addr
    for b in sorted(data, key=lambda b:b['addr']):
        print(f"  VMA 0x{b['addr']:08x}..0x{b['addr']+b['payload']:08x}  ({b['payload']:>8,} o)  file 0x{b['data_off']:06x}")
