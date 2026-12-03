"""Pad scripts for pcsx2_capture.py: comma- or line-separated `frame:BUTTON[+BUTTON]/held` (frames of 1/60 s, held 1 by
default; `#` starts a comment line). `frame:BUTTON/held*every*count` repeats a press `count` times, `every` frames apart.
"""
BUTTONS = {'UP', 'DOWN', 'LEFT', 'RIGHT', 'START', 'SELECT', 'L3', 'R3', 'SQUARE', 'CROSS', 'CIRCLE', 'TRIANGLE',
           'L1', 'R1', 'L2', 'R2', 'LUP', 'LDOWN', 'LLEFT', 'LRIGHT', 'RUP', 'RDOWN', 'RLEFT', 'RRIGHT'}
# The left stick's names (the port's pad scripts: LUP ...) as the virtual pad presses them (its directions move the
# d-pad and the left stick together).
VPAD = {'LUP': 'UP', 'LDOWN': 'DOWN', 'LLEFT': 'LEFT', 'LRIGHT': 'RIGHT'}


def native(presses, offset, before=()):
    """The port's --pad-script text: the presses shifted by offset frames (after `before`, already absolute)."""
    items = list(before) + [(f + offset, held, name) for f, held, name in presses]
    return ','.join(f'{f}:{name}/{held}' for f, held, name in sorted(items)) + '\n'


def parse(text):
    presses = []
    for line in text.splitlines():
        line = line.split('#', 1)[0]
        for item in line.split(','):
            item = item.strip()
            if not item:
                continue
            frame, rest = item.split(':')
            names, _, timing = rest.partition('/')
            parts = (timing or '1').split('*')
            held = int(parts[0])
            every, count = (int(parts[1]), int(parts[2])) if len(parts) == 3 else (0, 1)
            for k in range(count):
                for name in names.split('+'):
                    if name not in BUTTONS:
                        raise ValueError(f'unknown button {name!r} in {item!r}')
                    presses.append((int(frame) + k * every, held, name))
    return sorted(presses)
