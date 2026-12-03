"""Pair PCSX2 captures with the port's (by picture: the native frame nearest each PCSX2 one) and lay them out side by
side: PCSX2 | port | their difference (x4), one row a pair, with each pair's mean difference (0..255, grey 64 x 48).

  python tools/pcsx2/compare.py PCSX2_DIR NATIVE_DIR OUT.png [--rows N] [--skip-dark L] [--list OUT.txt]

The PCSX2 captures are pcsx2_capture.py's (640 x 480); the port's any PNGs (resized to 640 x 480). Rows: N pairs spread
over the matched ones (all with --rows 0); captures darker than L (mean grey) are left out (fades, black frames).
"""
import argparse, glob, os
from PIL import Image, ImageChops, ImageDraw, ImageStat


def small(im):
    return im.convert('L').resize((64, 48))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('pcsx2'); ap.add_argument('native'); ap.add_argument('out')
    ap.add_argument('--rows', type=int, default=8)
    ap.add_argument('--skip-dark', type=float, default=12)
    ap.add_argument('--list')
    a = ap.parse_args()
    nat = []
    for p in sorted(glob.glob(os.path.join(a.native, '*.png'))):
        im = Image.open(p).convert('RGB').resize((640, 480))
        if ImageStat.Stat(im.convert('L')).mean[0] >= a.skip_dark:
            nat.append((p, im, small(im)))
    pairs = []
    for p in sorted(glob.glob(os.path.join(a.pcsx2, 'pcsx2_*.png'))):
        im = Image.open(p).convert('RGB').resize((640, 480))
        if ImageStat.Stat(im.convert('L')).mean[0] < a.skip_dark:
            continue
        s = small(im)
        best = min(nat, key=lambda n: ImageStat.Stat(ImageChops.difference(s, n[2])).mean[0])
        d = ImageStat.Stat(ImageChops.difference(s, best[2])).mean[0]
        pairs.append((d, p, im, best[0], best[1]))
    if a.list:
        with open(a.list, 'w') as f:
            for d, p, _, q, _ in pairs:
                f.write(f'{os.path.basename(p)} {os.path.basename(q)} {d:.1f}\n')
    rows = pairs if a.rows <= 0 or len(pairs) <= a.rows else [pairs[round(i * (len(pairs) - 1) / (a.rows - 1))] for i in range(a.rows)]
    W, H = 320, 240
    sheet = Image.new('RGB', (3 * W + 8, len(rows) * (H + 18) + 18), (24, 24, 24))
    draw = ImageDraw.Draw(sheet)
    for x, t in ((0, 'PCSX2'), (W + 4, 'port (native)'), (2 * W + 8, 'difference x4')):
        draw.text((x + 4, 3), t, fill=(230, 230, 230))
    for k, (d, p, im, q, nm) in enumerate(rows):
        y = 18 + k * (H + 18)
        diff = ImageChops.difference(im, nm).point(lambda v: min(255, v * 4))
        for x, pic in ((0, im), (W + 4, nm), (2 * W + 8, diff)):
            sheet.paste(pic.resize((W, H)), (x, y))
        draw.text((4, y + H + 3), f'{os.path.basename(p)}  ~  {os.path.basename(q)}   mean difference {d:.1f}', fill=(200, 200, 200))
    sheet.save(a.out)
    ds = sorted(d for d, *_ in pairs)
    print(f'{len(pairs)} pairs; mean difference: median {ds[len(ds) // 2]:.1f}, max {ds[-1]:.1f}' if ds else 'no pairs')


if __name__ == '__main__':
    main()
