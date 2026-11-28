# Resolve RVAs in a PE image to the nearest exported function name.
#   python3 pe_exports.py <dll> <rva> [<rva> ...]
# Image base recorded in the file is subtracted, so pass RVA - image base.
import struct
import sys


def exports(path):
    data = open(path, 'rb').read()
    e_lfanew = struct.unpack_from('<I', data, 0x3c)[0]
    coff = e_lfanew + 4
    nsec, = struct.unpack_from('<H', data, coff + 2)
    opt = coff + 20
    magic, = struct.unpack_from('<H', data, opt)
    dd = opt + (112 if magic == 0x20b else 96)
    exp_rva, exp_size = struct.unpack_from('<II', data, dd)
    sec = opt + struct.unpack_from('<H', data, coff + 16)[0]
    sections = []
    for i in range(nsec):
        s = sec + i * 40
        vsize, vaddr, rsize, raddr = struct.unpack_from('<IIII', data, s + 8)
        sections.append((vaddr, vsize, raddr))

    def off(rva):
        for vaddr, vsize, raddr in sections:
            if vaddr <= rva < vaddr + max(vsize, 1):
                return raddr + (rva - vaddr)
        raise ValueError('rva %#x is not in a section' % rva)

    e = off(exp_rva)
    nnames, = struct.unpack_from('<I', data, e + 0x18)
    names_rva, = struct.unpack_from('<I', data, e + 0x20)
    ords_rva, = struct.unpack_from('<I', data, e + 0x24)
    funcs_rva, = struct.unpack_from('<I', data, e + 0x1c)
    out = []
    for i in range(nnames):
        nrva, = struct.unpack_from('<I', data, off(names_rva) + i * 4)
        o = struct.unpack_from('<H', data, off(ords_rva) + i * 2)[0]
        frva, = struct.unpack_from('<I', data, off(funcs_rva) + o * 4)
        p = off(nrva)
        end = data.index(b'\0', p)
        out.append((frva, data[p:end].decode('latin1')))
    out.sort()
    return out


def main():
    path = sys.argv[1]
    table = [n for _, n in exports(path) if True]
    rvas = [int(x, 0) for x in sys.argv[2:]]
    rva_list = [r for r, _ in exports(path)]
    for r in rvas:
        lo, hi = 0, len(rva_list) - 1
        best = None
        while lo <= hi:
            mid = (lo + hi) // 2
            if rva_list[mid] <= r:
                best = mid
                lo = mid + 1
            else:
                hi = mid - 1
        if best is None:
            print('%#x -> ?' % r)
        else:
            print('%#x -> %s (+%#x)' % (r, table[best], r - rva_list[best]))


if __name__ == '__main__':
    main()
