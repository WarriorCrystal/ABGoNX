"""Write imports.txt for the recompiled runtime straight from libABK.so's dynamic relocations.

Every relocation against an undefined dynamic symbol (functions and data such as _ctype_, __sF,
SL_IID_*) becomes one line: <slot (Ghidra address)> <reloc type> <original word, hex> <name>.
Ghidra's relocation table drops the names of data relocations, so this replaces its list.

usage: python -I elf_imports.py <libABK.so> <out imports.txt>
"""
import struct
import sys

GHIDRA_BASE = 0x10000


def main(lib, out):
    b = open(lib, 'rb').read()
    assert b[:4] == b'\x7fELF' and b[4] == 1, 'expected a 32-bit ELF'
    e_shoff, = struct.unpack_from('<I', b, 0x20)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', b, 0x2e)
    secs = []
    for i in range(e_shnum):
        secs.append(struct.unpack_from('<IIIIIIIIII', b, e_shoff + i * e_shentsize))
    shstr = secs[e_shstrndx]

    def name_of(off, strtab):
        s = strtab[4] + off
        return b[s:b.index(b'\0', s)].decode()

    def sec_name(sec):
        return name_of(sec[0], shstr)

    dynsym = next(s for s in secs if s[1] == 11)          # SHT_DYNSYM
    dynstr = secs[dynsym[6]]
    syms = []
    for i in range(dynsym[5] // 16):
        st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from('<IIIBBH', b, dynsym[4] + i * 16)
        syms.append((name_of(st_name, dynstr), st_shndx))

    # file offset of a virtual address (for the original word at the slot)
    loads = []
    e_phoff, = struct.unpack_from('<I', b, 0x1c)
    e_phentsize, e_phnum = struct.unpack_from('<HH', b, 0x2a)
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz = struct.unpack_from('<IIIII', b, e_phoff + i * e_phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz))

    def word_at(va):
        for v, o, n in loads:
            if v <= va < v + n:
                return struct.unpack_from('<I', b, o + va - v)[0]
        return 0

    lines = []
    for s in secs:
        if s[1] != 9:                                      # SHT_REL
            continue
        for i in range(s[5] // 8):
            r_offset, r_info = struct.unpack_from('<II', b, s[4] + i * 8)
            sym, typ = r_info >> 8, r_info & 0xff
            if sym == 0:
                continue
            name, shndx = syms[sym]
            if shndx != 0 or not name:                     # defined inside the library
                continue
            lines.append('%08x %d %08x %s' % (r_offset + GHIDRA_BASE, typ, word_at(r_offset), name))
    with open(out, 'w', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    print('%d import slots -> %s' % (len(lines), out))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(__doc__)
        sys.exit(1)
    main(sys.argv[1], sys.argv[2])
