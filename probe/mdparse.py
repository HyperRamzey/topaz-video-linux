# Minimal Windows x64 minidump reader: exception, thread contexts, modules.
#   python3 mdparse.py <dump.dmp>
# Prints the faulting thread's exception, RIP/RSP, the owning module+offset,
# and stack words that fall inside known module ranges (a rough backtrace).
import struct
import sys

STREAM_THREAD_LIST = 3
STREAM_MODULE_LIST = 4
STREAM_EXCEPTION = 6
STREAM_SYSTEM_INFO = 7


class MD:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        d = self.d
        sig, _ver, nstreams, dir_rva, _checksum = struct.unpack_from('<IIIII', d, 0)
        assert sig == 0x504d444d, hex(sig)
        self.streams = {}
        for i in range(nstreams):
            t, size, rva = struct.unpack_from('<III', d, dir_rva + i * 12)
            self.streams[t] = (size, rva)

    def modinfo(self):
        size, rva = self.streams[STREAM_MODULE_LIST]
        (n,) = struct.unpack_from('<I', self.d, rva)
        mods = []
        base = rva + 4
        for i in range(n):
            off = base + i * 108
            image_base, image_size = struct.unpack_from('<QI', self.d, off)
            name_rva, = struct.unpack_from('<I', self.d, off + 20)
            (nlen,) = struct.unpack_from('<I', self.d, name_rva)
            name = self.d[name_rva + 4:name_rva + 4 + nlen].decode('utf-16-le')
            mods.append((image_base, image_size, name))
        return mods

    def exception(self):
        size, rva = self.streams[STREAM_EXCEPTION]
        tid, = struct.unpack_from('<I', self.d, rva)
        code, flags = struct.unpack_from('<II', self.d, rva + 8)
        addr, = struct.unpack_from('<Q', self.d, rva + 24)
        nparams, = struct.unpack_from('<I', self.d, rva + 32)
        params = struct.unpack_from('<15Q', self.d, rva + 40)
        ctx_size, ctx_rva = struct.unpack_from('<II', self.d, rva + 160)
        return tid, code, flags, addr, nparams, params, (ctx_size, ctx_rva)

    def threads(self):
        size, rva = self.streams[STREAM_THREAD_LIST]
        (n,) = struct.unpack_from('<I', self.d, rva)
        out = []
        for i in range(n):
            off = rva + 4 + i * 48
            tid, _susp, _prio_class, _prio = struct.unpack_from('<IIII', self.d, off)
            stack_start, stack_size, stack_rva = struct.unpack_from('<QII', self.d, off + 24)
            ctx_size, ctx_rva = struct.unpack_from('<II', self.d, off + 40)
            out.append(dict(tid=tid, stack=(stack_start, stack_size, stack_rva),
                            ctx=(ctx_size, ctx_rva)))
        return out


def reg64(d, off):
    return struct.unpack_from('<Q', d, off)[0]


def module_at(mods, addr):
    for base, size, name in mods:
        if base <= addr < base + size:
            return base, name
    return None


def main():
    md = MD(sys.argv[1])
    mods = md.modinfo()
    print('modules:', len(mods))
    tid, code, flags, addr, nparams, params, (ctx_size, ctx_rva) = md.exception()
    print('exception thread %#x code %#x flags %#x addr %#x nparams %d' %
          (tid, code, flags, addr, nparams))
    for i in range(min(nparams, 15)):
        print('  param[%d] = %#x' % (i, params[i]))
    hit = module_at(mods, addr)
    print('fault module:', ('%s+%#x' % (hit[1], addr - hit[0])) if hit else 'unknown')

    ctx = ctx_rva
    names = ['rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi',
             'r8', 'r9', 'r10', 'r11', 'r12', 'r13', 'r14', 'r15', 'rip']
    regs = {names[i]: reg64(md.d, ctx + 0x78 + i * 8) for i in range(17)}
    print('regs:', ' '.join('%s=%#x' % (k, v) for k, v in regs.items()))
    rsp = regs['rsp']
    rip_hit = module_at(mods, regs['rip'])
    print('rip module:', ('%s+%#x' % (rip_hit[1], regs['rip'] - rip_hit[0]))
          if rip_hit else 'unknown')

    # Stack scan: every word that points into a module's text.
    th = [t for t in md.threads() if t['tid'] == tid][0]
    start, ssize, srva = th['stack']
    print('stack %#x..%#x mapped %d' % (start, start + ssize, ssize))
    lo = max(rsp, start)
    data = md.d[srva:srva + ssize]
    print('--- stack candidates (rsp first) ---')
    for i in range((lo - start) // 8, ssize // 8):
        val, = struct.unpack_from('<Q', data, i * 8)
        m = module_at(mods, val)
        if m and val != regs['rip']:
            print('%#x: %s+%#x' % (start + i * 8, m[1], val - m[0]))


if __name__ == '__main__':
    main()
