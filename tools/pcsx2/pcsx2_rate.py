"""The game's frame rate in PCSX2, through PINE: the frame limiter's frame start (0x4e8740, the COP0 Count each game
frame begins at: docs/RECOMP_NOTES.md, Speed) read every millisecond; each change is a game frame. Prints the game
frames each second of wall time, from PCSX2's start (run beside pcsx2_route.py, or once PCSX2 runs).

  python tools/pcsx2/pcsx2_rate.py OUT.txt [--seconds S] [--port 28012]
"""
import argparse, sys, time, os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pine import Pine

FRAME_START = 0x4e8740


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--seconds', type=float, default=330)
    ap.add_argument('--port', type=int, default=28012)
    a = ap.parse_args()
    t0 = time.perf_counter()
    pine = None
    while pine is None and time.perf_counter() - t0 < 60:
        try:
            pine = Pine(port=a.port)
        except OSError:
            time.sleep(0.2)
    if pine is None:
        sys.exit('no PINE link')
    t0 = time.perf_counter()
    last, second, frames = None, 0, 0
    with open(a.out, 'w') as f:
        while time.perf_counter() - t0 < a.seconds:
            try:
                v = pine.read([(FRAME_START, 4)])[0]
            except IOError:  # (no game running yet: PINE refuses the read)
                time.sleep(0.05)
                continue
            except OSError:
                break  # PCSX2 closed
            now = time.perf_counter() - t0
            if int(now) != second:
                f.write(f'{second} {frames}\n'); f.flush()
                second, frames = int(now), 0
            if last is not None and v != last:
                frames += 1
            last = v
            time.sleep(0.001)
    pine.close()


if __name__ == '__main__':
    main()
