"""PCSX2's EE memory (32 MB) written to a file through PINE, after a delay (run beside pcsx2_route.py), to compare
with the port's --dump-ram (and VU1's data memory into OUT.bin.vu1: COD5_DUMP_VU1).

  python tools/pcsx2/pcsx2_dump.py OUT.bin --after S [--port 28012]
"""
import argparse, os, struct, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pine import Pine


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--after', type=float, required=True)
    ap.add_argument('--port', type=int, default=28012)
    a = ap.parse_args()
    time.sleep(a.after)
    pine = Pine(port=a.port, timeout=30)
    t0 = time.perf_counter()
    with open(a.out, 'wb') as f:
        step = 8 * 4096
        for base in range(0, 0x2000000, step):
            vals = pine.read([(base + i, 8) for i in range(0, step, 8)])
            f.write(struct.pack(f'<{len(vals)}Q', *vals))
    try:  # VU1's data memory as the EE sees it (0x1100c000, 16 KB), if PINE reads it
        vu1 = pine.read([(0x1100c000 + i, 8) for i in range(0, 0x4000, 8)])
        with open(a.out + '.vu1', 'wb') as f:
            f.write(struct.pack(f'<{len(vu1)}Q', *vu1))
    except (OSError, IOError) as e:
        print('VU1 memory not read:', e, flush=True)
    print(f'dumped in {time.perf_counter() - t0:.1f} s', flush=True)


if __name__ == '__main__':
    main()
