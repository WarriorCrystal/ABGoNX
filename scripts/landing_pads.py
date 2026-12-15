"""List the C++ landing pads of libABK.so (ARM EHABI: .ARM.exidx -> .ARM.extab -> GCC LSDA).

Output, one per line: <function start> <landing pad>   (Ghidra addresses, hex)
The recompiler puts a label at each landing pad and lets the function resume there after
the unwinder (restore_core_regs) picks it.

usage: python -I landing_pads.py <libABK.so> <out landing_pads.txt>
"""
import struct
import sys

GHIDRA_BASE = 0x10000


def prel31(word, where):
    off = word & 0x7fffffff
    if off & 0x40000000:
        off -= 0x80000000
    return (where + off) & 0xffffffff


def main(lib, out):
    b = open(lib, 'rb').read()
    e_phoff, = struct.unpack_from('<I', b, 0x1c)
    e_phentsize, e_phnum = struct.unpack_from('<HH', b, 0x2a)
    loads, exidx = [], None
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz = struct.unpack_from('<IIIII', b, e_phoff + i * e_phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz))
        elif p_type == 0x70000001:                      # PT_ARM_EXIDX
            exidx = (p_vaddr, p_filesz)

    def off(va):
        for v, o, n in loads:
            if v <= va < v + n:
                return o + va - v
        raise ValueError('unmapped %x' % va)

    def u32(va):
        return struct.unpack_from('<I', b, off(va))[0]

    def u8(va):
        return b[off(va)]

    def uleb(va):
        r = s = 0
        while True:
            x = u8(va); va += 1
            r |= (x & 0x7f) << s; s += 7
            if not x & 0x80:
                return r, va

    def enc(va, e, func):
        fmt = e & 0x0f
        if e == 0xff:
            return None, va
        if fmt == 0x01:
            v, va = uleb(va)
        elif fmt == 0x03:
            v = u32(va); va += 4
        elif fmt == 0x0b:
            v = u32(va); va += 4
        elif fmt == 0x02:
            v = struct.unpack_from('<H', b, off(va))[0]; va += 2
        else:
            raise ValueError('encoding %x' % e)
        return v, va

    pads = set()
    nfun = 0
    va, size = exidx
    for i in range(size // 8):
        e = va + 8 * i
        func = prel31(u32(e), e)
        w = u32(e + 4)
        if w == 1 or w & 0x80000000:                     # cantunwind / inline compact
            continue
        tab = prel31(w, e + 4)
        h = u32(tab)
        if h & 0x80000000:                               # compact model in extab: no LSDA from GCC
            continue
        # generic model: personality, then opcode words, then the LSDA
        n = u32(tab + 4) >> 24
        lsda = tab + 8 + 4 * n
        try:
            lp_enc = u8(lsda); p = lsda + 1
            lpstart, p = enc(p, lp_enc, func)
            if lpstart is None:
                lpstart = func
            tt_enc = u8(p); p += 1
            if tt_enc != 0xff:
                _, p = uleb(p)
            cs_enc = u8(p); p += 1
            cs_len, p = uleb(p)
            end = p + cs_len
            while p < end:
                start, p = enc(p, cs_enc, func)
                length, p = enc(p, cs_enc, func)
                lp, p = enc(p, cs_enc, func)
                action, p = uleb(p)
                if lp:
                    pads.add((func, lpstart + lp))
            nfun += 1
        except (ValueError, IndexError, struct.error):
            continue
    with open(out, 'w', newline='\n') as f:
        for fn, lp in sorted(pads):
            f.write('%08x %08x\n' % (fn + GHIDRA_BASE, lp + GHIDRA_BASE))
    print('%d landing pads in %d functions -> %s' % (len(pads), nfun, out))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(__doc__)
        sys.exit(1)
    main(sys.argv[1], sys.argv[2])
