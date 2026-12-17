#!/usr/bin/env python3
"""build_sonde.py — construit la sonde shift-lifting v1.

Hook : remplace les 8 octets du CALL abs32 vers slite_lift à VMA 0x8c0c305e
par un CALL abs32 vers notre payload placé en zone libre 0x8491c7d4
(via fill_to_data.py-style conversion FILL→DATA).

Payload : appelle le vrai slite_lift (préserve flux + args R0/R1), puis
log("shift-lifting", line=1, "slite_lift fired") via log() @ 0x8c053a20.

Signature log() OS 1.7.3+0 confirmée par désasm caller :
    R0 = level ; R1 = path ; R2 = line ; P1 = fmt ; varargs via stack
    CALL abs32 0x8c053a20

LINK/UNLINK sauvegarde RETS automatiquement (semantique Blackfin standard) :
    LINK n  : [--SP]=RETS ; [--SP]=FP ; FP=SP ; SP-=n
    UNLINK  : SP=FP ; FP=[SP++] ; RETS=[SP++]
Donc le payload peut faire 2 CALLs (slite_lift + log) sans manip explicite RETS.

Usage : python3 -I tools/build_sonde.py <os.ldr stock> [<out.ldr>]
"""
import hashlib, os, struct, sys

STOCK_SHA  = 'd134eb1ac7ad88e8370d988329cd5d7419f016005b1d269034f9cf7166fad0ec'
STOCK_SIZE = 2079016

PAYLOAD_VMA = 0x8491c7d4   # bloc FILL 4.2Mo libre
HOOK_VMA    = 0x8c0c305e   # CALL abs32 slite_lift à écraser
TRUE_SLITE_LIFT = 0x8d4ede64
TRUE_LOG        = 0x8c053a20

# Octets originaux attendus au site de hook (CALL abs32 0x8d4ede64)
HOOK_EXPECTED = bytes.fromhex('00de4e8d64de0000')


def abs32_call(target):
    """8 octets pour CALL abs32 vers target (Blackfin+ prefix 0x00de)."""
    H = (target >> 16) & 0xFFFF
    L = target & 0xFFFF
    return bytes([0x00, 0xDE]) + struct.pack('<HH', H, L) + b'\x00\x00'


def ldp32_rx(reg, imm32):
    """6 octets pour LDP32 Rx = imm32 (prefix 0xD8)."""
    H = (imm32 >> 16) & 0xFFFF
    L = imm32 & 0xFFFF
    return bytes([reg & 7, 0xD8]) + struct.pack('<HH', H, L)


def ldp32_px(reg, imm32):
    """6 octets pour LDP32 Px = imm32 (prefix 0xDA)."""
    H = (imm32 >> 16) & 0xFFFF
    L = imm32 & 0xFFFF
    return bytes([reg & 7, 0xDA]) + struct.pack('<HH', H, L)


def ldi_short(reg, imm):
    """2 octets pour Rn = imm (R0..R7, imm petit). Format 0x60XX."""
    # imm encoding: byte_lo = (imm << 3) | reg_bits. Pour R0: reg_bits=0.
    # Observed: R0=0 -> 0x6000, R0=1 -> 0x6008, R0=2 -> 0x6010, R0=3 -> 0x6018
    # R1=0 -> 0x6100 ? À vérifier. Utilisons LDP32 pour safety sur R1, R2.
    assert reg == 0, "ldi_short seulement validé pour R0"
    return struct.pack('<H', 0x6000 | ((imm & 0x1F) << 3))


# Payload code (code + données inline en fin)
def build_payload():
    """Assemble le payload binaire. Retourne (bytes, tag_offset, fmt_offset)."""
    # Code
    code = b''
    code += bytes.fromhex('00e80000')              # LINK 0x0
    code += abs32_call(TRUE_SLITE_LIFT)            # CALL slite_lift
    code += ldi_short(0, 3)                        # R0 = 3 (level=info)
    # placeholders for TAG and FMT LDP32 — on les calcule après
    # (on sait les offsets : fin = len(code) + 6 + 6 + 6 + 8 + 4 + 2 = +32)
    # TAG goes at code_end, FMT after TAG
    # Code total jusqu'ici = 4 + 8 + 2 = 14 octets
    # Reste code = 6 (ldp32 R1) + 6 (ldp32 R2) + 6 (ldp32 P1) + 8 (call log) + 4 (UNLINK) + 2 (RTS) = 32
    # Code total = 14 + 32 = 46 octets
    TAG_OFFSET = 46
    TAG_STR = b'shift-lifting\x00'                 # 14 octets
    FMT_OFFSET = TAG_OFFSET + len(TAG_STR)
    FMT_STR = b'slite_lift fired\x00'              # 17 octets

    tag_vma = PAYLOAD_VMA + TAG_OFFSET
    fmt_vma = PAYLOAD_VMA + FMT_OFFSET

    code += ldp32_rx(1, tag_vma)                   # LDP32 R1 = tag_vma  (path)
    code += ldp32_rx(2, 1)                         # LDP32 R2 = 1        (line)
    code += ldp32_px(1, fmt_vma)                   # LDP32 P1 = fmt_vma  (fmt)
    code += abs32_call(TRUE_LOG)                   # CALL log
    code += bytes.fromhex('01e80000')              # UNLINK
    code += bytes.fromhex('1000')                  # RTS

    assert len(code) == 46, f"code attendu 46 octets, got {len(code)}"

    payload = code + TAG_STR + FMT_STR
    # align to 4 bytes (LDR friendly)
    while len(payload) % 4 != 0:
        payload += b'\x00'
    return payload, TAG_OFFSET, FMT_OFFSET


def main():
    src = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else 'os_sonde_shift_lifting.ldr'
    D = bytearray(open(src, 'rb').read())
    sha = hashlib.sha256(D).hexdigest()
    if len(D) != STOCK_SIZE or sha != STOCK_SHA:
        sys.exit(f"REFUS : entree non stock (len={len(D)}, sha256={sha}). Attendu {STOCK_SHA}, {STOCK_SIZE}o.")

    payload, tag_off, fmt_off = build_payload()
    print(f"[payload] {len(payload)} octets @ VMA 0x{PAYLOAD_VMA:08x}")
    print(f"  code: 0..46 | tag @0x{PAYLOAD_VMA+tag_off:08x} | fmt @0x{PAYLOAD_VMA+fmt_off:08x}")
    print(f"  payload hex (46o code): {payload[:46].hex()}")

    # 1) convert FILL block @ PAYLOAD_VMA to DATA holding payload
    # on utilise la logique de fill_to_data.py (prefix sig AD, FILL bit 0x100)
    import os.path
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    SIG = 0xAD; FILL_BIT = 0x100

    def set_chk(code, addr, cnt, arg):
        code &= 0xFF00FFFF
        hdr = bytearray(struct.pack('<IIII', code, addr, cnt, arg))
        x = 0
        for b in hdr: x ^= b
        hdr[2] = x
        return bytes(hdr)

    def parse_blocks(buf):
        out=[]; off=0
        while off+16 <= len(buf):
            c, a, n, r = struct.unpack_from('<IIII', buf, off)
            if c >> 24 != SIG: raise ValueError(f"@0x{off:x}")
            fill = bool(c & FILL_BIT)
            out.append(dict(hdr=off, code=c, addr=a, cnt=n, arg=r,
                            data=off+16, fill=fill, payload=0 if fill else n))
            off += 16 + (0 if fill else n)
            if c & 0x8000: break
        return out

    blocks = parse_blocks(bytes(D))
    tgt_fill = next((b for b in blocks if b['fill'] and b['addr'] == PAYLOAD_VMA), None)
    if not tgt_fill:
        sys.exit(f"REFUS : pas de bloc FILL @ VMA 0x{PAYLOAD_VMA:x}")
    if len(payload) > tgt_fill['cnt']:
        sys.exit(f"REFUS : payload {len(payload)} > FILL {tgt_fill['cnt']}")

    first = blocks[0]
    new_first = set_chk(first['code'], first['addr'], first['cnt'], first['arg'] + 16 + len(payload))
    data_hdr  = set_chk(tgt_fill['code'] & ~FILL_BIT, PAYLOAD_VMA, len(payload), 0)
    fill_hdr  = set_chk(tgt_fill['code'], PAYLOAD_VMA + len(payload),
                         tgt_fill['cnt'] - len(payload), tgt_fill['arg'])

    new_D = bytearray()
    new_D += new_first
    new_D += D[first['hdr']+16 : tgt_fill['hdr']]
    new_D += data_hdr + payload
    new_D += fill_hdr
    new_D += D[tgt_fill['hdr']+16 : ]

    # 2) apply trampoline : overwrite CALL abs32 at HOOK_VMA with CALL to payload
    # on doit retrouver HOOK_VMA dans le file (après insertion payload avant)
    def v2f(blocks, vma):
        for b in blocks:
            if not b['fill'] and b['payload'] and b['addr'] <= vma < b['addr']+b['payload']:
                return b['data'] + (vma - b['addr'])
        return None

    blocks2 = parse_blocks(bytes(new_D))
    hook_off = v2f(blocks2, HOOK_VMA)
    if hook_off is None:
        sys.exit(f"REFUS : HOOK_VMA 0x{HOOK_VMA:x} introuvable après injection")

    actual = bytes(new_D[hook_off:hook_off+8])
    if actual != HOOK_EXPECTED:
        sys.exit(f"REFUS : octets stock inattendus au hook : {actual.hex()} (attendu {HOOK_EXPECTED.hex()})")

    new_D[hook_off:hook_off+8] = abs32_call(PAYLOAD_VMA)
    print(f"[trampoline] HOOK_VMA 0x{HOOK_VMA:x} (file 0x{hook_off:x}) : {HOOK_EXPECTED.hex()} -> {abs32_call(PAYLOAD_VMA).hex()}")

    # 3) écrire
    open(out, 'wb').write(new_D)
    print(f"\n[OK] {out}")
    print(f"     taille  {len(new_D)} o (stock {STOCK_SIZE} + {len(new_D) - STOCK_SIZE})")
    print(f"     SHA256  {hashlib.sha256(new_D).hexdigest()}")


if __name__ == '__main__':
    main()
