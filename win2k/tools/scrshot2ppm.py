# scrshot2ppm.py LOG PREFIX: every SCRSHOT block of a serial log as PREFIX-k.ppm
import sys
k = 0; rows = None
for raw in open(sys.argv[1], 'rb'):
    t = raw.replace(b'\0', b'').strip()
    if t.startswith(b'SCRSHOT begin'):
        _, _, w, h = t.split(); w = int(w); h = int(h); rows = []
    elif t == b'SCRSHOT end' and rows is not None:
        k += 1
        with open('%s-%d.ppm' % (sys.argv[2], k), 'wb') as f:
            f.write(b'P6 %d %d 255\n' % (w, h))
            for r in rows:
                b = bytes.fromhex(r.decode())[:w*3].ljust(w*3, b'\0')
                f.write(bytes(b[i + 2 - 2*(i % 3)] for i in range(len(b))))
        print('wrote', k, w, h, len(rows)); rows = None
    elif rows is not None and len(t) >= w * 6:
        rows.append(t[:w*6])
