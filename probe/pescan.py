# PE helpers for ad-hoc analysis of large binaries without IDA.
#   python3 pescan.py refs <pe> <string>      -- find RIP-relative lea refs to a string
#   python3 pescan.py strings-near <pe> <file_offset> <delta> -- list strings near an offset
import struct
import sys


class PE:
    def __init__(self, path):
        self.data = open(path, 'rb').read()
        d = self.data
        self.e_lfanew = struct.unpack_from('<I', d, 0x3c)[0]
        coff = self.e_lfanew + 4
        self.nsec, = struct.unpack_from('<H', d, coff + 2)
        opt = coff + 20
        self.optsz, = struct.unpack_from('<H', d, coff + 16)
        magic, = struct.unpack_from('<H', d, opt)
        self.image_base, = struct.unpack_from('<Q', d, opt + 24) if magic == 0x20b \
            else (struct.unpack_from('<I', d, opt + 28)[0],)
        if isinstance(self.image_base, tuple):
            self.image_base = self.image_base[0]
        self.sections = []
        sec = opt + self.optsz
        for i in range(self.nsec):
            s = sec + i * 40
            name = d[s:s + 8].rstrip(b'\0').decode('latin1')
            vsize, vaddr, rsize, raddr = struct.unpack_from('<IIII', d, s + 8)
            chars, = struct.unpack_from('<I', d, s + 36)
            self.sections.append(dict(name=name, vaddr=vaddr, vsize=vsize,
                                      raddr=raddr, rsize=rsize, chars=chars))

    def rva_to_off(self, rva):
        for s in self.sections:
            if s['vaddr'] <= rva < s['vaddr'] + max(s['vsize'], s['rsize'], 1):
                return s['raddr'] + (rva - s['vaddr'])
        return None

    def off_to_rva(self, off):
        for s in self.sections:
            if s['raddr'] <= off < s['raddr'] + s['rsize']:
                return s['vaddr'] + (off - s['raddr'])
        return None

    def executable(self):
        return [s for s in self.sections if s['chars'] & 0x20000000]


def find_string(pe, needle):
    out = []
    start = 0
    while True:
        i = pe.data.find(needle, start)
        if i < 0:
            break
        out.append(i)
        start = i + 1
    return out


def scan_lea(pe, target_rvas):
    """Find `lea r64, [rip+disp32]` in executable sections pointing at target_rvas."""
    hits = []
    for s in pe.executable():
        lo = s['raddr']
        hi = lo + min(s['rsize'], s['vsize'])
        buf = pe.data
        for i in range(lo, hi - 7):
            b = buf[i]
            if b not in (0x48, 0x4c):
                continue
            if buf[i + 1] != 0x8d:
                continue
            if (buf[i + 2] & 0xc7) != 0x05:
                continue
            disp, = struct.unpack_from('<i', buf, i + 3)
            insn_rva = pe.off_to_rva(i)
            if insn_rva is None:
                continue
            tgt = insn_rva + 7 + disp
            if tgt in target_rvas:
                hits.append((insn_rva, tgt))
    return hits


def strings_near(pe, off, delta, minlen=5):
    lo = max(0, off - delta)
    hi = min(len(pe.data), off + delta)
    out = []
    i = lo
    while i < hi:
        if 0x20 <= pe.data[i] < 0x7f:
            j = i
            while j < hi and 0x20 <= pe.data[j] < 0x7f:
                j += 1
            if j - i >= minlen:
                out.append((i, pe.data[i:j].decode('latin1')))
            i = j
        else:
            i += 1
    return out


def imports(pe):
    """Yield (iat_rva, dll, name) for every import."""
    d = pe.data
    opt = pe.e_lfanew + 4 + 20
    magic, = struct.unpack_from('<H', d, opt)
    dd = opt + (112 if magic == 0x20b else 96)
    imp_rva, imp_size = struct.unpack_from('<II', d, dd + 8)
    if not imp_rva:
        return
    off = pe.rva_to_off(imp_rva)
    while True:
        oft, _ts, _fc, name_rva, ft = struct.unpack_from('<IIIII', d, off)
        if not name_rva:
            break
        noff = pe.rva_to_off(name_rva)
        end = d.find(b'\0', noff)
        dll = d[noff:end].decode('latin1')
        thunk = pe.rva_to_off(oft or ft)
        i = 0
        while True:
            val, = struct.unpack_from('<Q', d, thunk + i * 8)
            if val == 0:
                break
            if val & (1 << 63):
                name = 'ord#%d' % (val & 0xffff)
            else:
                hint_off = pe.rva_to_off(val & 0x7fffffff)
                nend = d.find(b'\0', hint_off + 2)
                name = d[hint_off + 2:nend].decode('latin1')
            yield ft + i * 8, dll, name
            i += 1
        off += 20


def delay_imports(pe):
    """Yield (iat_rva, dll, name) for delay-loaded imports."""
    d = pe.data
    opt = pe.e_lfanew + 4 + 20
    magic, = struct.unpack_from('<H', d, opt)
    dd = opt + (112 if magic == 0x20b else 96)
    de_rva, de_size = struct.unpack_from('<II', d, dd + 13 * 8)
    if not de_rva:
        return
    off = pe.rva_to_off(de_rva)
    while True:
        attrs, name_rva, _hmod, iat, int_rva, _biat, _uiat, _ts = \
            struct.unpack_from('<IIIIIIII', d, off)
        if not name_rva:
            break
        noff = pe.rva_to_off(name_rva)
        end = d.find(b'\0', noff)
        dll = d[noff:end].decode('latin1')
        thunk = pe.rva_to_off(int_rva)
        i = 0
        while True:
            val, = struct.unpack_from('<Q', d, thunk + i * 8)
            if val == 0:
                break
            if val & (1 << 63):
                nm = 'ord#%d' % (val & 0xffff)
            else:
                hint_off = pe.rva_to_off(val & 0x7fffffff)
                nend = d.find(b'\0', hint_off + 2)
                nm = d[hint_off + 2:nend].decode('latin1')
            yield iat + i * 8, dll, nm
            i += 1
        off += 32


def pdata_functions(pe):
    """Yield (begin_rva, end_rva) from the x64 exception directory (.pdata)."""
    d = pe.data
    opt = pe.e_lfanew + 4 + 20
    magic, = struct.unpack_from('<H', d, opt)
    dd = opt + (112 if magic == 0x20b else 96)
    exc_rva, exc_size = struct.unpack_from('<II', d, dd + 3 * 8)
    if not exc_rva:
        return
    off = pe.rva_to_off(exc_rva)
    for i in range(exc_size // 12):
        begin, end, _unwind = struct.unpack_from('<III', d, off + i * 12)
        yield begin, end


def func_of(pe, rva):
    for begin, end in pdata_functions(pe):
        if begin <= rva < end:
            return begin, end
    return None


def string_refs_in(pe, begin_rva, end_rva):
    """All rip-relative lea targets inside [begin,end) that land in a .rdata string."""
    d = pe.data
    out = []
    lo = pe.rva_to_off(begin_rva)
    hi = pe.rva_to_off(end_rva)
    if lo is None or hi is None:
        return out
    for i in range(lo, hi - 7):
        b = d[i]
        if b not in (0x48, 0x4c):
            continue
        if d[i + 1] != 0x8d:
            continue
        if (d[i + 2] & 0xc7) != 0x05:
            continue
        disp, = struct.unpack_from('<i', d, i + 3)
        insn_rva = pe.off_to_rva(i)
        if insn_rva is None:
            continue
        tgt = insn_rva + 7 + disp
        off = pe.rva_to_off(tgt)
        if off is None:
            continue
        end = d.find(b'\0', off)
        if end > off and end - off >= 3:
            s = d[off:end]
            if all(0x20 <= c < 0x7f for c in s):
                out.append((insn_rva, tgt, s.decode('latin1')))
    return out


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return
    cmd, path, arg = sys.argv[1], sys.argv[2], sys.argv[3]
    pe = PE(path)
    if cmd == 'func':
        rva = int(arg, 0)
        r = func_of(pe, rva)
        print('func containing %#x: %s' % (rva, ('%#x - %#x' % r) if r else None))
        if r:
            for insn, tgt, s in string_refs_in(pe, *r):
                print('%#x -> %#x %r' % (insn, tgt, s))
    elif cmd in ('imports', 'delay'):
        want = [int(x, 0) for x in sys.argv[4:]]
        table = imports(pe) if cmd == 'imports' else delay_imports(pe)
        for iat, dll, name in table:
            if not want or iat in want:
                print('%#x %s %s' % (iat, dll, name))
    elif cmd == 'refs':
        offs = find_string(pe, arg.encode())
        rvas = set()
        for o in offs:
            r = pe.off_to_rva(o)
            if r is not None:
                rvas.add(r)
        print('string found at offs', [hex(o) for o in offs], 'rvas', [hex(r) for r in rvas])
        for hit, _tgt in scan_lea(pe, rvas):
            print('ref rva=%#x file_off=%#x' % (hit, pe.rva_to_off(hit)))
    elif cmd == 'strings-near':
        off = int(arg, 0)
        delta = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0x400
        for o, s in strings_near(pe, off, delta):
            print('%#x %r' % (o, s))
    else:
        print(__doc__)


if __name__ == '__main__':
    main()
