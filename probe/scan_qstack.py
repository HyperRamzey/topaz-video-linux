# gdb helper: scan thread stacks for return addresses inside the app's PE images.
# Wine maps PE executable sections anonymously, so ranges come from each image's
# PE header (base from /proc/pid/maps, size from OptionalHeader.SizeOfImage).
#   sudo gdb -p <pid> -x probe/scan_qstack.py -batch
import gdb

pid = gdb.selected_inferior().pid
inf = gdb.selected_inferior()
maps = open('/proc/%d/maps' % pid).read()

base = {}
for line in maps.splitlines():
    parts = line.split()
    if len(parts) < 6:
        continue
    path = ' '.join(parts[5:])
    if not (path.endswith('.dll') or path.endswith('.exe')):
        continue
    a = int(parts[0].split('-')[0], 16)
    if path not in base or a < base[path]:
        base[path] = a

mods = []
for path, b in base.items():
    try:
        hdr = bytes(inf.read_memory(b, 0x400))
        e_lfanew = int.from_bytes(hdr[0x3c:0x40], 'little')
        size = int.from_bytes(hdr[e_lfanew + 0x18 + 0x38:e_lfanew + 0x18 + 0x3c], 'little')
        if not (0x1000 <= size <= 0x4000000):
            raise ValueError('bad size')
    except Exception as e:
        continue
    mods.append((b, b + size, path.split('/')[-1]))

for t in inf.threads():
    t.switch()
    try:
        sp = int(gdb.parse_and_eval('(unsigned long)$sp'))
        mem = bytes(inf.read_memory(sp, 0x10000))
    except Exception:
        continue
    hits = []
    for i in range(0, len(mem) - 7, 8):
        v = int.from_bytes(mem[i:i + 8], 'little')
        if v < 0x10000:
            continue
        for a, b, name in mods:
            if a <= v < b:
                hits.append((i, v, name))
                break
    if len(hits) >= 2:
        print('LWP %s sp=%x hits=%d' % (t.ptid[1], sp, len(hits)))
        for i, v, name in hits[:40]:
            print('   +%04x %x %s' % (i, v, name))
