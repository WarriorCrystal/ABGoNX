# Keep guest core registers and flags in C locals inside each recompiled function (gen/funcs_*.c).
#
# Recompile.java emits every register access as a load or store on c->regs (RD4(c, 0x20), WR1(c, 0x61, ..)).
# Those stores must all happen in order, so the C compiler cannot keep r0-r12, sp, lr or the flags in host
# registers, and computes every flag of every compare. This pass rewrites each function so that:
#   - the core registers (4-byte, 0x20-0x5c, temporaries 0x80 and 0xb4) and flags (1-byte, 0x60-0x6a) it
#     uses are locals (R20, F61...), loaded from c->regs at entry;
#   - before anything that reads or writes c->regs itself (calls, imports, indirect jumps, neon_ls) and
#     before every return, the locals the function writes are stored back (spill);
#   - after such a call, and on the exception landing path (L_unwind), they are loaded again (reload).
# The early returns inside the CALL macros (exception unwinding, a callee that popped the caller's frame)
# return without spilling: then c->regs already holds the state to return with.
# VFP registers (s0-s31, d0-d31 at 0x300-0x3ff) become 32-bit slot locals (V300...; a d register is two) in
# functions that make no calls, access them only as s and d registers and use no NEON helper; VFP conversions (vfp_cvt) are
# decoded here into operations on the slots. Otherwise they stay in memory.
# Idempotent: rewritten functions carry /* regcache */.
# usage: python regcache.py port/gen/funcs_*.c (build.ps1 runs it after the translator)
import re, sys

CORE = set(range(0x20, 0x60, 4)) | {0x80, 0xb4}
FLAGS = set(range(0x60, 0x6b))
# Ghidra's per-instruction scratch registers (tmpNG tmpZR tmpCY tmpOV shift_carry, mult_addr): written and read
# within one instruction, so plain locals, never stored
TEMPS = {0x64, 0x65, 0x66, 0x67, 0x68, 0x80}
# (Not reloading the callee-saved r4-r11 after calls was tried: it makes the C compiler keep them in host
# callee-saved registers, and every function saves more of those; more code overall.)
HEAD = re.compile(r'^(?:__attribute__\(\([^)]*\)\) )?void f_[0-9a-f]{8}(?:_orig)?\(Ctx \*RT_RESTRICT c\) \{$')
ACC = re.compile(r'\b(RD|WR)(1|2|4|8|16)\(c, (0x[0-9a-f]+)')
RD = re.compile(r'\bRD(1|4|8)\(c, (0x[0-9a-f]+)\)')
WR = re.compile(r'\bWR(1|4)\(c, (0x[0-9a-f]+), ')
WR8 = re.compile(r'\bWR8\(c, (0x[0-9a-f]+), ')
CALLS = re.compile(r'\b(?:CALL|CALLE|CALLI|CALLIE|rt_import|rt_jump|neon_ls|f_[0-9a-f]{8}(?:_orig)?)\(c\b')
HCOND = re.compile(r'\bh_cond\(c, ')
CVT = re.compile(r'\bvfp_cvt\(c, (0x[0-9a-f]+)u\);')
VFP = range(0x300, 0x400)       # s0-s31 / d0-d31, as 32-bit slots V300..V3fc (d registers are two slots)

def name(kind, off): return '%s%x' % ('Fg' if kind == 'F' else kind, off)   # Fg: F64 is a helper
def kind_of(size, off):         # which local holds this access, or None (stays in memory)
    if size == 4 and off in CORE: return 'R'
    if size == 1 and off in FLAGS: return 'F'
    return None

def cvt_code(w):                # a VFP int<->float conversion on slot locals (as vfp_cvt in rt/vfp.h), or None
    opc2, sz, op = (w >> 16) & 0xf, (w >> 8) & 1, (w >> 7) & 1
    Vd, D, Vm, M = (w >> 12) & 0xf, (w >> 22) & 1, w & 0xf, (w >> 5) & 1
    S = lambda n: 'V%x' % (0x300 + 4 * n)
    if opc2 == 8:                                    # integer -> float
        d, m = ((D << 4 | Vd) if sz else (Vd << 1 | D)), Vm << 1 | M
        x = '(double)(s32)%s' % S(m) if op else '(double)%s' % S(m)
        if sz: return '{ u64 _c = B64(%s); %s = (u32)_c; %s = (u32)(_c >> 32); }' % (x, S(2 * d), S(2 * d + 1)), [m], [2 * d, 2 * d + 1]
        return '{ %s = B32((float)%s); }' % (S(d), x), [m], [d]
    if (opc2 & 0xe) == 0xc:                          # float -> integer
        d, m = Vd << 1 | D, ((M << 4 | Vm) if sz else (Vm << 1 | M))
        v = 'F64((u64)%s << 32 | %s)' % (S(2 * m + 1), S(2 * m)) if sz else '(double)F32(%s)' % S(m)
        return '{ %s = (u32)vfp_to_int(%s, 32, %d, %d); }' % (S(d), v, int(not (opc2 & 1)), op), ([2 * m, 2 * m + 1] if sz else [m]), [d]
    return None

def match_paren(s, i):          # s[i] == '(' -> index after the matching ')'
    d = 0
    for j in range(i, len(s)):
        ch = s[j]
        if ch == '(': d += 1
        elif ch == ')':
            d -= 1
            if d == 0: return j + 1
    raise ValueError('unbalanced')

def process(path):
    src = open(path, encoding='utf-8').read()
    lines = src.split('\n')
    out, i, n = [], 0, 0
    while i < len(lines):
        l = lines[i]
        if HEAD.match(l) and 'optnone' not in l and not (i + 1 < len(lines) and lines[i + 1] == '  /* regcache */'):
            j = i + 1
            while lines[j] != '}': j += 1
            body = '\n'.join(lines[i + 1:j]) + '\n'
            r = transform(body)
            if r is None: out.extend(lines[i:j + 1])
            else:
                out.append(l); out.append('  /* regcache */'); out.append(r[0].rstrip('\n')); out.append('}'); n += 1
            i = j + 1
            continue
        out.append(l); i += 1
    open(path, 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
    return n

def transform(body):
    # the spill and reload text is written with cc (the same Ctx) so the final rewrite of c->regs accesses
    # into locals leaves it alone
    regs = {}                    # (kind, off) -> written?
    def use(k, w):
        if w: regs[k] = True
        else: regs.setdefault(k, False)
    # VFP slots only in functions without calls: around a call every written slot would be stored and every
    # used one reloaded, which costs more than it saves (measured); the hot float code is leaf math anyway
    vfp_ok = 'neon_dp(' not in body and 'neon_ls(' not in body and not CALLS.search(body)
    for m in ACC.finditer(body):
        size, off, w = int(m.group(2)), int(m.group(3), 16), m.group(1) == 'WR'
        if off in VFP:
            if size not in (4, 8) or off % size: vfp_ok = False
            continue
        k = kind_of(size, off)
        if k: use((k, off), w)
    if HCOND.search(body):
        for f in (0x60, 0x61, 0x62, 0x63): use(('F', f), False)
    cvts = {}
    if vfp_ok:
        for m in ACC.finditer(body):
            size, off, w = int(m.group(2)), int(m.group(3), 16), m.group(1) == 'WR'
            if off in VFP:
                for o in range(off, off + size, 4): use(('V', o), w)
        for m in CVT.finditer(body):
            w = int(m.group(1), 16)
            r = cvt_code(w)
            if r:
                cvts[w] = r[0]
                for n in r[1]: use(('V', 0x300 + 4 * n), False)
                for n in r[2]: use(('V', 0x300 + 4 * n), True)
    if not regs: return None
    vslots = sorted(o for k, o in regs if k == 'V')
    ty = {'R': 'u32', 'F': 'u8', 'V': 'u32'}
    sz = {'R': 4, 'F': 1, 'V': 4}
    def st(keys): return ' '.join('WR%d(cc, 0x%x, %s);' % (sz[k], o, name(k, o)) for k, o in keys)
    def ld(keys): return ' '.join('%s = RD%d(cc, 0x%x);' % (name(k, o), sz[k], o) for k, o in keys)
    spill = st(k for k, w in sorted(regs.items()) if w and k[1] not in TEMPS)
    reload = ld(k for k in sorted(regs) if k[1] not in TEMPS)
    spill_v = st(k for k, w in sorted(regs.items()) if w and k[0] == 'V')
    reload_v = ld(k for k in sorted(regs) if k[0] == 'V')
    # 1. calls: spill before; reload after, or return straight away (tail call)
    out, i = [], 0
    for m in CALLS.finditer(body):
        if m.start() < i: continue
        end = match_paren(body, body.index('(', m.start()))
        if body[end] != ';': raise ValueError('call not a statement: ' + body[m.start():end + 20])
        call = body[m.start():end + 1]
        rest = re.match(r'\s*return;', body[end + 1:])
        out.append(body[i:m.start()])
        if rest:
            out.append('{ %s %s return/*rc*/; }' % (spill, call)); i = end + 1 + rest.end()
        else:
            out.append('{ %s %s %s }' % (spill, call, reload)); i = end + 1
    out.append(body[i:])
    body = ''.join(out)
    # 2. returns
    body = re.sub(r'\breturn;', '{ %s return; }' % spill, body).replace('return/*rc*/;', 'return;')
    # 3. the exception landing path enters with the landing pad's registers in c->regs
    body = body.replace('L_unwind:\n  switch (c->unwind_pc) {', 'L_unwind:\n  if (c->unwind_pc) { %s }\n  switch (c->unwind_pc) {' % reload)
    # 4. flags for conditional VFP instructions; VFP conversions (on the slots, or through memory)
    body = HCOND.sub('h_cond4(%s, %s, %s, %s, ' % tuple(name('F', f) for f in (0x60, 0x61, 0x62, 0x63)), body)
    if vslots:
        body = CVT.sub(lambda m: cvts.get(int(m.group(1), 16)) or '{ %s vfp_cvt(cc, %su); %s }' % (spill_v, m.group(1), reload_v), body)
        out, i = [], 0               # 64-bit VFP stores: two slots
        for m in WR8.finditer(body):
            if m.start() < i: continue
            off = int(m.group(1), 16)
            end = match_paren(body, body.index('(', m.start()))
            if body[end] != ';': raise ValueError('WR8 not a statement')
            out.append(body[i:m.start()])
            out.append('{ u64 _w8 = (u64)(%s); V%x = (u32)_w8; V%x = (u32)(_w8 >> 32); }' % (body[m.end():end - 1], off, off + 4))
            i = end + 1
        out.append(body[i:])
        body = ''.join(out)
    # 5. the accesses themselves
    def wr(m):
        size, off = int(m.group(1)), int(m.group(2), 16)
        k = 'V' if (off in VFP and vslots) else kind_of(size, off)
        return '%s = (%s)(' % (name(k, off), ty[k]) if k else m.group(0)
    def rd(m):
        size, off = int(m.group(1)), int(m.group(2), 16)
        if off in VFP and vslots:
            return 'V%x' % off if size == 4 else '((u64)V%x << 32 | V%x)' % (off + 4, off)
        k = kind_of(size, off)
        return name(k, off) if k else m.group(0)
    body = WR.sub(wr, body)
    body = RD.sub(rd, body)
    decl = '  Ctx *const cc = c;\n' + ''.join('  %s %s = %s;\n' % (ty[k], name(k, o), '0' if o in TEMPS else 'RD%d(c, 0x%x)' % (sz[k], o))
                                            for k, o in sorted(regs))
    return decl + body, regs

if __name__ == '__main__':
    total = 0
    for p in sys.argv[1:]:
        k = process(p); total += k
        print(p, k)
    print('functions rewritten:', total)
