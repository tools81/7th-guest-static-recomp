"""Control-flow discovery for OS-9 program modules.

Produces a set of decoded instructions reachable from the entry point and
other code pointers, plus a listing for inspection.
"""
import struct
import sys
from m68k import decode, DecodeError, CC
from os9mod import Module

MODULE_BASE = 0x00100000   # default; per-module bases come from game.json

# os9 calls that never return
NORETURN_OS9 = {0x06, 0x1e}  # F$Exit, F$RTE


class Analysis:
    def __init__(self, mod, extra_entries=(), extra_tables=(), a5=True):
        self.mod = mod
        self.base = mod.base
        self.code_lo = self.base + 0x48
        self.code_hi = self.base + mod.idataoff
        self.insns = {}
        self.funcs = set()
        self.labels = set()
        self.errors = {}
        self.jumptables = {}   # insn addr -> list of targets
        self.calltables = {}   # jsr T(pc,dN) through a word-offset table -> targets
        self.indirect = set()  # unresolved indirect jumps/calls
        self.code_ptrs = set()
        self.extra_tables = list(extra_tables)
        if a5 == 'auto':
            a5 = uses_a5_table(mod)
        self.uses_a5 = bool(a5)
        self.a5table = a5_jumptable(mod) if a5 else {}
        self.pcrel_calls = {}  # jsr/jmp d8(pc,dn.l) with dn loaded by move.l #imm -> target
        # Microware-style a6 stub table: 'jmp abs.l' stubs in idata (code-relative irefs)
        self.a6table = a6_stub_table(mod)
        self.a6_calls = {}     # insn addr -> statically known target of jsr/jmp d16(a6)
        work = [self.base + mod.execoff]
        for t in set(self.a6table.values()):
            work.append(t)
            self.funcs.add(t)
        for t in set(self.a5table.values()):
            work.append(t)
            self.funcs.add(t)
        self.funcs.add(self.base + mod.execoff)
        if mod.excptoff:
            work.append(self.base + mod.excptoff)
            self.funcs.add(self.base + mod.excptoff)
        for e in extra_entries:
            work.append(e)
            self.funcs.add(e)
        self.work = work
        self.run()
        # function pointers taken with lea/pea x(pc): accept those that start
        # with a function prologue (link / movem to the stack)
        while True:
            added = False
            for p in sorted(self.code_ptrs):
                if p in self.insns or p in self.errors or p & 1:
                    continue
                try:
                    i = decode(self.mod.data, self.base, p)
                except DecodeError:
                    continue
                if i.op == 'link' or (i.op == 'movem' and i.dst is not None and i.dst.kind == 'predec')                         or self.plausible_code(p):
                    self.add(p, func=True)
                    added = True
            if not added:
                break
            self.run()
        # Gap scan: code reached only through function pointers kept in data
        # (object method tables, 'bra.w' vector tables).  Accept prologues and
        # vector tables in undecoded space whose code decodes cleanly.
        while self.scan_gaps():
            self.run()
        self.names = macsbug_names(mod, self.funcs)

    def covered(self):
        cov = bytearray(self.code_hi - self.code_lo)
        for a, i in self.insns.items():
            for k in range(i.length):
                if self.code_lo <= a + k < self.code_hi:
                    cov[a + k - self.code_lo] = 1
        return cov

    def scan_gaps(self):
        cov = self.covered()
        d = self.mod.data
        added = False
        a = self.code_lo
        while a < self.code_hi - 4:
            if cov[a - self.code_lo] or a & 1:
                a += 1
                continue
            o = a - self.base
            w = (d[o] << 8) | d[o + 1]
            # vector table: at least 3 consecutive 'bra.w' entries
            n = 0
            while o + 4 * n + 4 <= len(d) and d[o + 4 * n] == 0x60 and d[o + 4 * n + 1] == 0                     and not cov[min(a + 4 * n - self.code_lo, len(cov) - 1)]:
                n += 1
            if n >= 3:
                ok = []
                for k in range(n):
                    e = a + 4 * k
                    off = (d[o + 4 * k + 2] << 8) | d[o + 4 * k + 3]
                    if off & 0x8000: off -= 0x10000
                    t = e + 2 + off
                    if self.in_code(t) and not t & 1:
                        ok.append(e)
                if len(ok) == n:
                    for e in ok:
                        self.add(e, func=True)
                    added = True
                    a += 4 * n
                    continue
            if w == 0x4e56 or w == 0x48e7:
                try:
                    i = decode(d, self.base, a)
                except DecodeError:
                    i = None
                if i is not None and (i.op == 'link' or (i.op == 'movem' and i.dst is not None and i.dst.kind == 'predec'))                         and self.plausible_code(a):
                    self.add(a, func=True)
                    added = True
            a += 2
        return added

    def pops_return(self, t):
        """callee starts with 'movea.l (sp)+,An': it takes its return address as
        a pointer to inline data (e.g. an error string) and does not return
        to the instruction after the call"""
        try:
            i = decode(self.mod.data, self.base, t)
        except DecodeError:
            return False
        return (i.op == 'movea' and i.size == 'l' and i.src.kind == 'postinc' and i.src.reg == 7)

    def plausible_code(self, start, limit=600):
        """Speculative recursive descent from a pointer that has no prologue:
        accept it only if everything reachable decodes cleanly, stays in the
        code area, lands on instruction boundaries and ends in rts/jmp/bra."""
        seen = {}
        work = [start]
        ends = 0
        while work:
            a = work.pop()
            if a in seen or a in self.insns:
                continue
            if not self.in_code(a) or a & 1 or a in self.errors or len(seen) > limit:
                return False
            try:
                i = decode(self.mod.data, self.base, a)
            except DecodeError:
                return False
            seen[a] = i
            op = i.op
            if op in ('illegal', 'stop', 'reset', 'linea', 'linef', 'rte'):
                return False
            nxt = a + i.length
            if op == 'bra':
                work.append(i.target); ends += 1
            elif op in ('b', 'db', 'bsr'):
                work += [i.target, nxt]
            elif op in ('rts', 'rtr'):
                ends += 1
            elif op == 'jmp':
                ends += 1
            elif op == 'os9' and i.extra in NORETURN_OS9:
                ends += 1
            else:
                work.append(nxt)
        # no instruction may overlap another one
        cover = {}
        for a, i in list(seen.items()) + list(self.insns.items()):
            for k in range(1, i.length):
                cover[a + k] = 1
        if any(a in cover for a in seen):
            return False
        return ends > 0

    def in_code(self, a):
        return self.code_lo <= a < self.code_hi

    def add(self, a, func=False):
        if not self.in_code(a) or a & 1:
            return
        if func:
            self.funcs.add(a)
        self.labels.add(a)
        if a not in self.insns:
            self.work.append(a)

    def run(self):
        while self.work:
            a = self.work.pop()
            self.trace(a)

    def trace(self, a):
        while True:
            if a in self.insns or a in self.errors:
                return
            if not self.in_code(a):
                self.errors[a] = 'outside code'
                return
            try:
                i = decode(self.mod.data, self.base, a)
            except DecodeError as e:
                self.errors[a] = str(e)
                return
            self.insns[a] = i
            nxt = a + i.length
            op = i.op
            # code pointers via lea/pea pc-relative
            for ea in (i.src, i.dst):
                if ea is not None and ea.kind == 'pcdisp' and op in ('lea', 'pea'):
                    if self.in_code(ea.addr):
                        self.code_ptrs.add(ea.addr)
            if op in ('bra',):
                self.add(i.target)
                return
            if op == 'b' or op == 'db':
                self.add(i.target)
                self.labels.add(nxt)
                a = nxt
                continue
            if op == 'bsr':
                self.add(i.target, func=True)
                if self.pops_return(i.target):
                    return
                self.labels.add(nxt)
                a = nxt
                continue
            if op in ('jsr', 'jmp'):
                ea = i.src
                if ea.kind == 'pcdisp':
                    self.add(ea.addr, func=(op == 'jsr'))
                elif ea.kind == 'disp' and ea.reg == 5 and ea.disp in self.a5table:
                    ea.addr = self.a5table[ea.disp]
                    self.add(ea.addr, func=True)
                elif ea.kind == 'disp' and ea.reg == 6 and ea.disp in self.a6table:
                    # resolved for discovery only: the generated code still
                    # calls through the stub, so a different a6 stays correct
                    self.a6_calls[a] = self.a6table[ea.disp]
                    self.add(self.a6table[ea.disp], func=True)
                elif ea.kind == 'pcindex':
                    t = self.pcrel_const(i)
                    if t is not None:
                        self.pcrel_calls[a] = t
                        self.add(t, func=(op == 'jsr'))
                    else:
                        self.jumptable(i)
                else:
                    self.indirect.add(a)
                if op == 'jmp':
                    return
                self.labels.add(nxt)
                a = nxt
                continue
            if op in ('rts', 'rte', 'rtr', 'illegal', 'stop', 'reset'):
                return
            if op == 'os9':
                self.labels.add(nxt)
                if i.extra == 0x0A:
                    # F$Sleep unwinds to the dispatcher once per field and is
                    # re-executed from its own address (runtime/os9.c)
                    self.labels.add(a)
                if i.extra == 0x09:
                    # F$Icpt: the intercept routine is usually loaded with lea x(pc),a0
                    for back in range(2, 24, 2):
                        p = self.insns.get(a - back)
                        if p is not None and p.op == 'lea' and p.dst.reg == 0 and p.src.kind == 'pcdisp':
                            self.add(p.src.addr, func=True)
                            break
                if i.extra in NORETURN_OS9:
                    return
            if op == 'trap':
                self.labels.add(nxt)
            if op in ('linea', 'linef'):
                return
            a = nxt

    def pcrel_const(self, i):
        """Microware large-model call: move.l #imm,dN ; jsr d8(pc,dN.l)"""
        ea = i.src
        if not ea.xlong:
            return None
        for back in (6, 2):
            p = self.insns.get(i.addr - back)
            if p is None or p.addr + p.length != i.addr:
                continue
            if p.src is None or p.src.kind != 'imm' or p.size != 'l':
                continue
            if ea.xreg < 8 and p.op in ('move', 'moveq') and p.dst.kind == 'dn' and p.dst.reg == ea.xreg:
                return (ea.addr + p.src.value) & 0xffffffff
            if ea.xreg >= 8 and p.op == 'movea' and p.dst.kind == 'an' and p.dst.reg == ea.xreg - 8:
                return (ea.addr + p.src.value) & 0xffffffff
        return None

    def jumptable(self, i):
        """Compiler switch idiom:
              cmpi.x #N,d0 ; b(hi|gt) default ; ... add d0,d0
              move.w T(pc,d0),d0 ; jmp T-2(pc,d0.w)
           Table T holds N+1 word offsets relative to the jmp's ea base."""
        prev = self.insns.get(i.addr - 4)
        if prev is None or prev.op != 'move' or prev.src.kind != 'pcindex':
            self.indirect.add(i.addr)
            return
        if prev.size == 'w' and prev.dst.kind == 'dn' and i.src.xreg == prev.dst.reg and prev.src.xreg == prev.dst.reg:
            # unbounded word-offset table: read entries until the table runs
            # into the lowest target (tables sit right before their code)
            tbl = prev.src.addr
            base = i.src.addr
            targets = []
            lo = None
            k = 0
            while k < 512:
                ta = tbl + 2 * k
                if lo is not None and ta >= lo:
                    break
                if not self.in_code(ta):
                    break
                off = self.mod.w(ta - self.base)
                if off & 0x8000: off -= 0x10000
                t = base + off
                if not self.in_code(t) or t & 1 or (tbl <= t < ta + 2):
                    break
                targets.append(t)
                if t > tbl and (lo is None or t < lo):
                    lo = t
                k += 1
            if targets:
                for t in targets:
                    self.add(t, func=(i.op == 'jsr'))
                if i.op == 'jsr':
                    self.calltables[i.addr] = targets
                else:
                    self.jumptables[i.addr] = targets
                self.tables_data = getattr(self, 'tables_data', [])
                self.tables_data.append((tbl, 2 * len(targets)))
                return
            self.indirect.add(i.addr)
            return
        tbl = prev.src.addr
        base = i.src.addr
        # find the bound
        n = None
        a = prev.addr
        for _ in range(8):
            cands = [x for x in (a - 2, a - 4, a - 6, a - 8) if x in self.insns and
                     self.insns[x].addr + self.insns[x].length == a]
            if not cands:
                break
            a = cands[0]
            p = self.insns[a]
            if p.op == 'cmpi':
                n = p.src.value
                if p.size == 'b' and n & 0x80: n = None
                break
        if n is None or n > 512:
            self.indirect.add(i.addr)
            return
        targets = []
        for k in range(n + 1):
            off = self.mod.w(tbl - self.base + 2 * k)
            if off & 0x8000: off -= 0x10000
            t = base + off
            targets.append(t)
            self.add(t)
        self.jumptables[i.addr] = targets
        self.tables_data = getattr(self, 'tables_data', [])
        self.tables_data.append((tbl, 2 * (n + 1)))


def a5_jumptable(mod):
    """MPW-style jump table: idata = [tblsize, a5off, entries...]; entries are
    (dc.w seg, jmp abs.l) copied to a5+0x20.  Returns {a5 displacement: target}."""
    doff, b = mod.idata()
    tsize, a5off = struct.unpack('>II', b[0:8])
    tbl = {}
    for k in range((tsize - 0x20) // 8):
        e = b[8 + k * 8: 16 + k * 8]
        if len(e) < 8 or e[2:4] != bytes([0x4e, 0xf9]):
            continue
        tbl[0x20 + k * 8 + 2] = mod.base + struct.unpack('>I', e[4:8])[0]
    return tbl


def a6_stub_table(mod):
    """'jmp abs.l' stubs in the initialized data whose operand is relocated by a
    code-relative iref.  Programs call them with 'jsr d16(a6)' (a6 = data +
    0x8000 at process start).  Returns {a6 displacement: target}."""
    try:
        doff, b = mod.idata()
        code_refs, _ = mod.irefs()
    except Exception:
        return {}
    tbl = {}
    for r in code_refs:
        k = r - doff - 2                  # stub start, relative to idata
        if k < 0 or k + 6 > len(b) or b[k:k + 2] != bytes([0x4e, 0xf9]):
            continue
        t = mod.base + struct.unpack('>I', b[k + 2:k + 6])[0]
        if mod.base + 0x48 <= t < mod.base + mod.idataoff:
            tbl[(doff + k) - 0x8000] = t
    return tbl


def uses_a5_table(mod):
    """Heuristic: the initialized data is an MPW jump table (every entry a
    'dc.w seg; jmp abs.l' stub) as produced by Apple MPW / compatible
    compilers.  Microware C programs do not have one."""
    try:
        doff, b = mod.idata()
        tsize = struct.unpack('>I', b[0:4])[0]
    except Exception:
        return False
    n = (tsize - 0x20) // 8
    if n < 3 or 8 + n * 8 > len(b):
        return False
    return len(a5_jumptable(mod)) == n


def macsbug_names(mod, funcs):
    """Functions end with rts/jmp followed by a MacsBug symbol: byte 0x80+len, name."""
    import bisect
    d = mod.data
    fl = sorted(funcs)
    names = {}
    for o in range(0x48, mod.idataoff - 2):
        if d[o] & 0x80 and 0x82 <= d[o] <= 0x9f and o >= 2 and d[o-2:o] in (bytes([0x4e, 0x75]), bytes([0x4e, 0xd0]), bytes([0x4e, 0x73])):
            n = d[o] & 0x7f
            nm = d[o + 1:o + 1 + n]
            if all(32 < c < 127 for c in nm):
                a = mod.base + o
                k = bisect.bisect_right(fl, a) - 1
                if k >= 0 and fl[k] not in names:
                    names[fl[k]] = nm.decode()
    return names


def load(path=None, base=None):
    """load a module; defaults to the main program from game.json"""
    if path is None or base is None:
        import config
        m = config.load()['modules'][0]
        path = path or 'extracted/' + config.module_file(m)
        base = base if base is not None else m['base']
    data = open(path, 'rb').read()
    return Module(data, base)


def analyze_module(m):
    """Analysis for a game.json module entry"""
    import config
    mod = load('extracted/' + config.module_file(m), m['base'])
    extra = list(m['extra_entries'])
    lo, hi = mod.base + 0x48, mod.base + mod.idataoff
    extra += [a for a in config.load().get('discovered', []) if lo <= a < hi and a not in extra]
    return Analysis(mod, extra_entries=extra, a5=m['a5_table'])


def listing(an, out):
    mod = an.mod
    addrs = sorted(an.insns)
    prev_end = None
    for a in addrs:
        i = an.insns[a]
        if prev_end is not None and a != prev_end:
            out.write('\n; ---- gap %x-%x\n' % (prev_end, a) if a > prev_end else '; ---- overlap\n')
        if a in an.funcs:
            out.write('\n;================ func_%06x %s\n' % (a, an.names.get(a, '')))
        lab = 'L%06x:' % a if a in an.labels else ''
        raw = mod.data[a - an.base:a - an.base + i.length].hex()
        out.write('%-9s %06x  %-20s %s\n' % (lab, a, raw, i))
        prev_end = a + i.length


if __name__ == '__main__':
    # python tools/analyze.py [module index]  -> build/listing_<file>.asm
    import os
    import config
    cfg = config.load()
    idx = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    m = cfg['modules'][idx]
    an = analyze_module(m)
    os.makedirs('build', exist_ok=True)
    out = 'build/listing_%s.asm' % config.module_file(m)
    with open(out, 'w') as f:
        listing(an, f)
    print('listing written to', out, '(A5 jump table: %s)' % an.uses_a5)
    print('insns', len(an.insns), 'funcs', len(an.funcs), 'errors', len(an.errors), 'indirect', len(an.indirect))
    for a, e in sorted(an.errors.items())[:40]:
        print('err %x %s' % (a, e))
    print('jumptables', len(an.jumptables))
    extra = sorted(p for p in an.code_ptrs if p not in an.insns)
    print('lea/pea code ptrs not decoded:', ' '.join('%x' % x for x in extra))
    print('indirect:', ' '.join('%x' % x for x in sorted(an.indirect)))
    covered = sum(i.length for i in an.insns.values())
    print('code bytes covered %d of %d' % (covered, an.code_hi - an.code_lo))
