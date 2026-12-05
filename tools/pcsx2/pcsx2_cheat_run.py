"""Boot World at War in an isolated PCSX2 whose pad is a cheat (pcsx2_pad_pnach.py): no virtual pad, no device, so
it can run beside other projects' PCSX2 instances. Captures PCSX2's window every E seconds (PrintWindow, no focus
taken), each named by its time and the game's pad reads so far (pcsx2_tNNNNN_rNNNN.png, tenths of a second), and logs
the reads (log.txt).

  python tools/pcsx2/pcsx2_cheat_run.py SCRIPT OUTDIR [--seconds S] [--every E] [--data DIR] [--pine-slot N]

SCRIPT: pcsx2_pad_pnach.py's form, counted in reads (routes/ holds the routes to three levels). The data folder (DIR,
COD5_PCSX2_CHEAT_DATA) is PCSX2's -datapath, an instance of its own: DIR/PCSX2/inis/PCSX2.ini with no pad bindings,
[InputSources] SDL = false and Keyboard = false, an absolute Bios folder, PINE on its own slot (28013, read here for
the read count), slot 1 on a card file (PCSX2 needs a formatted card file: a folder card without its superblock is
taken as blank); DIR/PCSX2/gamesettings/SLUS-21746_BFF3DBCB.ini with [EmuCore] EnableCheats = true. The cheat goes to
DIR/PCSX2/cheats/SLUS-21746_BFF3DBCB.pnach (rewritten each run). See README.md.
"""
import argparse, os, struct, subprocess, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pcsx2_capture import ISO, PCSX2, grab, picture, window_of
from pine import Pine

DATA = os.environ.get('COD5_PCSX2_CHEAT_DATA', 'D:/BozoScratch/cod5/pcsx2_iso')
PNACH = 'SLUS-21746_BFF3DBCB.pnach'
READS = 0xc1010  # pcsx2_pad_pnach.py's read counter (--base 0xc1000)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('script'); ap.add_argument('outdir')
    ap.add_argument('--seconds', type=float, default=120); ap.add_argument('--every', type=float, default=3)
    ap.add_argument('--data', default=DATA); ap.add_argument('--pine-slot', type=int, default=28013)
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    cheats = os.path.join(a.data, 'PCSX2', 'cheats')
    os.makedirs(cheats, exist_ok=True)
    pnach = subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'pcsx2_pad_pnach.py'),
                            a.script], capture_output=True, text=True, check=True)
    print(pnach.stderr.strip())
    with open(os.path.join(cheats, PNACH), 'w', newline='\n') as f:
        f.write(pnach.stdout)
    proc = subprocess.Popen([PCSX2, '-datapath', a.data, '-batch', '-nofullscreen', '-fastboot', '--', ISO])
    t0, pine, n = time.perf_counter(), None, 0
    with open(os.path.join(a.outdir, 'log.txt'), 'w') as log:
        try:
            while time.perf_counter() - t0 < a.seconds:
                n += 1
                while time.perf_counter() < t0 + n * a.every:
                    time.sleep(0.01)
                t = time.perf_counter() - t0
                reads = -1
                try:
                    pine = pine or Pine(a.pine_slot)
                    reads = struct.unpack('<I', pine.read_bytes(READS, 4))[0]
                except Exception:
                    pine = None
                h = window_of(proc.pid)
                im = grab(h) if h else None
                if im:
                    picture(im).save(os.path.join(a.outdir, f'pcsx2_t{int(t * 10):05d}_r{reads}.png'))
                print(f'{t:7.1f} reads {reads}', file=log, flush=True)
        finally:
            proc.kill()
    print('done', a.outdir)


if __name__ == '__main__':
    main()
