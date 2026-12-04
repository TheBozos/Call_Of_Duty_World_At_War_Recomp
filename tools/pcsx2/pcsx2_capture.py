"""PCSX2 references for the port: boot World at War in PCSX2, optionally press a pad script through the hidden virtual
pad (tools/pcsx2/vpad.py: ViGEmBus + HidHide, no focus taken, no key injection), and capture PCSX2's window with
PrintWindow every E seconds, cropped to the game's 4:3 picture.

  python tools/pcsx2/pcsx2_capture.py OUTDIR [--seconds S] [--every E] [--script SCRIPT --start-after IMAGE]

SCRIPT: the port's pad script form, `frame:BUTTON/held` (frames of 1/60 s), pressed from the moment PCSX2's picture
first matches IMAGE (a native capture, e.g. the title menu): PCSX2's boot takes a different time each run. Without a
script nothing is pressed. Captures are named by their time in 1/60 s from launch (pcsx2_NNNNNN.png).
The virtual pad needs VPAD_VIGEM_CLIENT (VP2S_Recomp/build_usa/vigem/ViGEmClient.dll) and PCSX2's Pad 1 bound to it.
Adapted from Breath_Of_Fire_Dragon_Quarter_Recomp/tools/pcsx2 (itself from Shinobido_WOTN_Recomp's). PCSX2 runs from
its own data folder (-datapath DATA, COD5_PCSX2_DATA: a copy of the BIOS and settings, Pad 1 on the virtual pad, slot 1
on an empty folder card), so the shared Documents/PCSX2 settings are never changed.
"""
import argparse, ctypes, os, subprocess, sys, time
from ctypes import wintypes
from PIL import Image, ImageChops, ImageStat

PCSX2 = r'C:\Program Files\PCSX2\pcsx2-qt.exe'
ISO = os.environ.get('COD5_ISO', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'SLUS-21746 (1.00).iso'))
DATA = os.environ.get('COD5_PCSX2_DATA', 'D:/BozoScratch/cod5/pcsx2_data')
FRAME = 1 / 60
user32, gdi32 = ctypes.windll.user32, ctypes.windll.gdi32


def window_of(pid):
    """PCSX2's largest visible titled window (restored without focus if minimized)."""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def cb(h, _):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h) and user32.GetWindowTextLengthW(h) > 0:
            if user32.IsIconic(h):
                user32.ShowWindow(h, 4)  # SW_SHOWNOACTIVATE
            r = wintypes.RECT()
            user32.GetClientRect(h, ctypes.byref(r))
            found.append((r.right * r.bottom, h))
        return True

    user32.EnumWindows(cb, 0)
    found = [f for f in found if f[0] > 0]
    return max(found)[1] if found else None


def grab(h):
    r = wintypes.RECT()
    user32.GetClientRect(h, ctypes.byref(r))
    w, hh = r.right, r.bottom
    if w <= 0 or hh <= 0:
        return None
    hdc = user32.GetDC(h)
    mdc = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, hh)
    gdi32.SelectObject(mdc, bmp)
    user32.PrintWindow(h, mdc, 3)  # PW_CLIENTONLY | PW_RENDERFULLCONTENT

    class BMI(ctypes.Structure):
        _fields_ = [('biSize', wintypes.DWORD), ('biWidth', wintypes.LONG), ('biHeight', wintypes.LONG),
                    ('biPlanes', wintypes.WORD), ('biBitCount', wintypes.WORD), ('biCompression', wintypes.DWORD),
                    ('rest', wintypes.DWORD * 6)]

    bi = BMI()
    bi.biSize, bi.biWidth, bi.biHeight, bi.biPlanes, bi.biBitCount = 40, w, -hh, 1, 32
    buf = ctypes.create_string_buffer(w * hh * 4)
    gdi32.GetDIBits(mdc, bmp, 0, hh, buf, ctypes.byref(bi), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mdc)
    user32.ReleaseDC(h, hdc)
    return Image.frombuffer('RGBA', (w, hh), buf, 'raw', 'BGRA', 0, 1).convert('RGB')


def picture(im):
    """The game's 4:3 picture: between PCSX2's menu bar (21 px) and status bar (26 px), centred."""
    w, h = im.size
    y0, y1 = 21, h - 26
    ph = y1 - y0
    pw = min(w, ph * 4 // 3)
    x0 = (w - pw) // 2
    return im.crop((x0, y0, x0 + pw, y1)).resize((640, 480))


def distance(a, b):
    """Mean absolute difference of two pictures, small (64 x 48) and grey."""
    a = a.convert('L').resize((64, 48))
    b = b.convert('L').resize((64, 48))
    return ImageStat.Stat(ImageChops.difference(a, b)).mean[0]


def pcsx2_pids():
    out = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq pcsx2-qt.exe', '/FO', 'CSV', '/NH'], capture_output=True, text=True).stdout
    return {int(line.split('","')[1]) for line in out.splitlines() if line.startswith('"pcsx2-qt.exe"')}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdir')
    ap.add_argument('--seconds', type=float, default=80)
    ap.add_argument('--every', type=float, default=0.5)
    ap.add_argument('--script')
    ap.add_argument('--start-after')
    ap.add_argument('--match', type=float, default=12.0, help='the distance under which a picture matches IMAGE')
    ap.add_argument('--tap', help='a button tapped until IMAGE is matched (START: through the logos and the movie)')
    ap.add_argument('--tap-every', type=float, default=1.5)
    ap.add_argument('--tap-after', type=float, default=10, help='seconds from launch before the first tap')
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    # Every PCSX2 gets the virtual pad's presses: none may run beside this one (checked again at each capture).
    if pcsx2_pids():
        sys.exit('another PCSX2 is running: every PCSX2 gets the virtual pad presses, and its own pad reaches this one')
    presses = []
    pad = None
    if a.script or a.tap:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from vpad import VirtualPad
        from pad_script import parse
        presses = parse(open(a.script, encoding='utf-8').read()) if a.script else []
        pad = VirtualPad()
        pad.__enter__()
        time.sleep(1)
    target = Image.open(a.start_after).convert('RGB') if a.start_after else None
    proc = subprocess.Popen([PCSX2, '-datapath', DATA, '-batch', '-nofullscreen', '-fastboot', '--', os.path.abspath(ISO)])
    t0 = time.perf_counter()
    h = None
    started = None  # perf_counter when the script's frame 0 is
    events = []
    held = set()
    next_capture = t0 + a.every
    next_tap = t0 + a.tap_after
    tap_up = None
    try:
        while time.perf_counter() - t0 < a.seconds:
            now = time.perf_counter()
            if started is not None:
                while events and started + events[0][0] * FRAME <= now:
                    _, name, down = events.pop(0)
                    (held.add if down else held.discard)(name)
                    pad.set(held)
            if a.tap and started is None:
                if tap_up is not None and now >= tap_up:
                    pad.set(())
                    tap_up = None
                elif tap_up is None and now >= next_tap:
                    pad.set({a.tap})
                    tap_up, next_tap = now + 0.1, now + a.tap_every
            if now >= next_capture:
                next_capture += a.every
                if pcsx2_pids() - {proc.pid}:
                    if pad is not None:
                        pad.set(())
                    print('another PCSX2 started: stopped (the presses would reach both)', flush=True)
                    break
                h = h or window_of(proc.pid)
                im = grab(h) if h else None
                if im is None or im.size[1] < 100:  # (PCSX2 makes its windows anew: looked up again)
                    h = window_of(proc.pid)
                    im = grab(h) if h else None
                if im is not None:
                    pic = picture(im)
                    frame = int(round((now - t0) / FRAME))
                    pic.save(os.path.join(a.outdir, f'pcsx2_{frame:06d}.png'))
                    if target is not None and started is None and distance(pic, target) < a.match:
                        started = now
                        if tap_up is not None:
                            pad.set(())
                            tap_up = None
                        print(f'matched the start picture at {frame}: the script from here', flush=True)
                        from pad_script import VPAD
                        for f, dur, name in presses:
                            name = VPAD.get(name, name)
                            events += [(f, name, True), (f + dur, name, False)]
                        events.sort()
            time.sleep(0.002)
    finally:
        proc.kill()
        if pad:
            pad.__exit__(None, None, None)
    print('done', a.outdir, '(script started)' if started else '')


if __name__ == '__main__':
    main()
