"""cod5_prepare.py <SLUS_217.46> <out.elf>: the executable as bozo-recomp should read it.

SLUS_217.46 is stripped but keeps its section table: .text (0x100000-0x46d320) is the EE code; .vutext (0x46d320,
0x12ff0 bytes) is the VU microcode, flagged ALLOC|EXECINSTR like .text, so bozo-recomp would read it as MIPS: its
EXECINSTR flag is cleared. The program header (the load image) is unchanged, and the runner loads this file.
"""
import hashlib
import struct
import sys
from pathlib import Path

ELF_SHA1 = '37548378dbbbee40d0f2d38b592450de38f63bb9'  # SLUS_217.46, NTSC-U 1.00
TEXT = (1, 0x100000)
VUTEXT = (2, 0x46d320)
SHF_EXECINSTR = 4
SH = struct.Struct('<10I')


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    elf = bytearray(Path(sys.argv[1]).read_bytes())
    if hashlib.sha1(elf).hexdigest() != ELF_SHA1:
        print('SLUS_217.46: not the NTSC-U Call of Duty: World at War executable this port is built against', file=sys.stderr)
        return 1
    shoff = struct.unpack_from('<I', elf, 0x20)[0]
    for index, address in (TEXT, VUTEXT):
        s = list(SH.unpack_from(elf, shoff + index * 40))
        if s[3] != address:
            print(f'section {index} at {s[3]:#x}, expected {address:#x}', file=sys.stderr)
            return 1
    s = list(SH.unpack_from(elf, shoff + VUTEXT[0] * 40))
    s[2] &= ~SHF_EXECINSTR
    SH.pack_into(elf, shoff + VUTEXT[0] * 40, *s)
    out = Path(sys.argv[2])
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(elf)
    return 0


if __name__ == '__main__':
    sys.exit(main())
