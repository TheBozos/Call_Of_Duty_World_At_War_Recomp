"""World at War in PCSX2 along a route of the port's pictures: each step waits until PCSX2's picture matches one of the
port's captures (a menu), then presses its button through the hidden virtual pad (vpad.py); the screen has to change
before the next step is looked for (two steps on the same menu are not taken at once). After the last step a pad script
(the port's form, frames of 1/60 s from then) may be pressed. PCSX2's window is captured every E seconds throughout.

  python tools/pcsx2/pcsx2_route.py ROUTE OUTDIR [--seconds S] [--every E] [--then SCRIPT] [--match M]

ROUTE: one step a line, `IMAGE BUTTON` (IMAGE a capture of the port's, e.g. --capture-dir's frame_NNNNNN.png; BUTTON a
pad script name); `#` starts a comment. Captures are named by their time in 1/60 s from launch (pcsx2_NNNNNN.png); the
steps' times are printed. Needs VPAD_VIGEM_CLIENT (ViGEmClient.dll) and the data folder (pcsx2_capture.py).
"""
import argparse, os, subprocess, sys, time
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pcsx2_capture import PCSX2, ISO, DATA, FRAME, window_of, grab, picture, distance
from pad_script import parse, VPAD
from vpad import VirtualPad


def pcsx2_pids():
    out = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq pcsx2-qt.exe', '/FO', 'CSV', '/NH'], capture_output=True, text=True).stdout
    return {int(line.split('","')[1]) for line in out.splitlines() if line.startswith('"pcsx2-qt.exe"')}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('route')
    ap.add_argument('outdir')
    ap.add_argument('--seconds', type=float, default=300)
    ap.add_argument('--every', type=float, default=0.25)
    ap.add_argument('--then')
    ap.add_argument('--match', type=float, default=10.0)
    ap.add_argument('--changed', type=float, default=14.0, help='the distance from the last step\'s picture that counts as a change')
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    base = os.path.dirname(os.path.abspath(a.route))
    steps = []
    for line in open(a.route, encoding='utf-8'):
        line = line.split('#', 1)[0].split()
        if line:
            steps.append((os.path.join(base, line[0]), Image.open(os.path.join(base, line[0])).convert('RGB'), line[1]))
    if pcsx2_pids():
        sys.exit('another PCSX2 is running: every PCSX2 gets the virtual pad presses, and its own pad reaches this one')
    then = parse(open(a.then, encoding='utf-8').read()) if a.then else []
    with VirtualPad() as pad:
        time.sleep(3)  # (the pad settled before PCSX2 lists its controllers)
        print('virtual pad:', ', '.join(sorted(pad.paths)), flush=True)
        proc = subprocess.Popen([PCSX2, '-datapath', DATA, '-batch', '-nofullscreen', '-fastboot', '--', os.path.abspath(ISO)])
        t0 = time.perf_counter()
        h, step, last, need_change = None, 0, None, False
        release, events, started, held, pressed = None, [], None, set(), 0.0
        next_capture = t0 + a.every
        try:
            while time.perf_counter() - t0 < a.seconds:
                now = time.perf_counter()
                if release is not None and now >= release:
                    pad.set(())
                    release = None
                if started is not None:
                    while events and started + events[0][0] * FRAME <= now:
                        _, name, down = events.pop(0)
                        (held.add if down else held.discard)(name)
                        pad.set(held)
                if now >= next_capture:
                    next_capture += a.every
                    if pcsx2_pids() - {proc.pid}:
                        print('another PCSX2 started: stopped (the presses would reach both)', flush=True)
                        break
                    h = h or window_of(proc.pid)
                    im = grab(h) if h else None
                    if im is None or im.size[1] < 100:  # (PCSX2 makes its windows anew: looked up again)
                        h = window_of(proc.pid)
                        im = grab(h) if h else None
                    if im is None:
                        continue
                    pic = picture(im)
                    frame = int(round((now - t0) / FRAME))
                    pic.save(os.path.join(a.outdir, f'pcsx2_{frame:06d}.png'))
                    if need_change and distance(pic, last) >= a.changed:
                        need_change = False
                    elif need_change and release is None and now - pressed > 3 and distance(pic, steps[step - 1][1]) < a.match:
                        pad.set({VPAD.get(steps[step - 1][2], steps[step - 1][2])})  # (not taken yet: the menu ignores presses while it comes up)
                        release, pressed = time.perf_counter() + 0.15, now
                        print(f'{frame}: step {step} again', flush=True)
                    if step < len(steps) and not need_change and release is None:
                        path, target, button = steps[step]
                        d = distance(pic, target)
                        if d < a.match:
                            time.sleep(0.3)  # (the menu's own fade-in)
                            pad.set({VPAD.get(button, button)})
                            release, pressed = time.perf_counter() + 0.15, time.perf_counter()
                            print(f'{frame}: step {step + 1} ({os.path.basename(path)}, {d:.1f}) {button}', flush=True)
                            last, need_change, step = pic, True, step + 1
                            if step == len(steps) and then:
                                started = release + 0.1
                                for f, dur, name in then:
                                    name = VPAD.get(name, name)
                                    events += [(f, name, True), (f + dur, name, False)]
                                events.sort()
                                print(f'{frame}: the script from here', flush=True)
                time.sleep(0.002)
        finally:
            proc.kill()
    print(f'done: {step} of {len(steps)} steps', a.outdir)


if __name__ == '__main__':
    main()
