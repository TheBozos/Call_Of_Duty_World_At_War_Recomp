"""cod5_vu1_gen.py <SLUS_217.46> <out.cpp> [entries.txt]: Call of Duty: World at War's VU1 microprograms as native C++.

(From Breath_Of_Fire_Dragon_Quarter_Recomp's tools/cod5_vu1_gen.py, itself from Onimusha_Recomp's oni_vu1_gen.py: the
same translation and pair model, tools/cod5_vu0_pairs.py.)

Asura draws its 3D with VU1. The microprograms are in .vutext (0x46d320..0x480310): DMA packets whose VIF MPG codes
upload a program (consecutive MPGs to consecutive micro addresses form one image). The executable keeps no symbols, so
an image is named by its place (vu1_46d32c ...). Entries: micro address 0, every pair after an E bit, and the micro
addresses listed in entries.txt ("<image> 0x<byte address>" per line: MSCAL targets seen in the game's VIF streams).
A program is recognised at run time by the hash of its words. Anything the translator does not know is refused, so a
different image cannot be translated silently.
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cod5_vu0_pairs as vu0  # noqa: E402

CODE = (0x46d320, 0x480310)  # .vutext: the VU1 packets and their microprograms
TEXT_BASE, TEXT_OFFSET = 0x100000, 0x80
ALL_ENTRIES = True  # (Asura's MSCAL targets are computed at run time)
# The hot programs also get a tight translation (<name>_fast): entered only at the starts known (address 0, the pairs
# after an E bit, entries.txt) and jumping through vi only to subroutine returns, so a pair is no longer a place any
# jump may land and the compiler keeps the cycle count, the pipes and Q in registers across pairs. Any other start or
# computed jump goes on in the full translation (io.slow says where).
FAST = {"vu1_473f3c", "vu1_47addc", "vu1_47123c", "vu1_46e2ec", "vu1_47e08c"}

# The EFU: sub-op -> (name, latency in cycles, C++ expression of P's new bits from the source register).
EFU = {
    0x70: ("ESADD", 11, "efuSadd({s})"), 0x71: ("ERSADD", 18, "efuRsadd({s})"),
    0x72: ("ELENG", 18, "efuLeng({s})"), 0x73: ("ERLENG", 24, "efuRleng({s})"),
    0x74: ("EATANxy", 54, "efuAtanXy({s})"), 0x75: ("EATANxz", 54, "efuAtanXz({s})"),
    0x76: ("ESUM", 12, "efuSum({s})"),
    0x78: ("ESQRT", 12, "efuSqrt({f})"), 0x79: ("ERSQRT", 18, "efuRsqrt({f})"), 0x7A: ("ERCPR", 12, "efuRcpr({f})"),
    0x7C: ("ESIN", 29, "efuSin({f})"), 0x7D: ("EATAN", 54, "efuAtan({f})"), 0x7E: ("EEXP", 44, "efuExp({f})"),
}


def elf(path):
    d = open(path, "rb").read()
    word = lambda a: struct.unpack_from("<I", d, a - TEXT_BASE + TEXT_OFFSET)[0]
    return word, []


def images(word, labels):
    """The MPG uploads in .vutext, consecutive ones (one to the micro address where the last ended) as one image:
    [(name, {pair index: (lower, upper)}, {micro byte address: label})]."""
    found, a = [], CODE[0]
    while a < CODE[1]:
        code = word(a)
        if (code >> 24) & 0x7F == 0x4A and (a + 4) % 8 == 0:
            num, addr = (code >> 16) & 0xFF or 256, code & 0xFFFF
            # (Vu1_scr00's three MPGs, 0, 256 and 512, with a VIF NOP between them)
            joined = found and addr and found[-1]["end"] == addr and found[-1]["next"] <= a <= found[-1]["next"] + 12                 and all(word(g) == 0 for g in range(found[-1]["next"], a, 4))
            if joined:
                img = found[-1]
            else:
                img = {"at": a, "mem": {}, "entries": {}, "end": 0}
                found.append(img)
            data = a + 4
            for k in range(num):
                img["mem"][addr + k] = (word(data + 8 * k), word(data + 8 * k + 4))
            for value, name in labels:
                if data <= value < data + 8 * num and (value - data) % 8 == 0 and name.startswith("_$"):
                    img["entries"][(addr + (value - data) // 8) * 8] = name
            img["end"] = addr + num
            a = data + 8 * num
            img["next"] = a
            continue
        a += 4
    return [(f"vu1_{img['at']:06x}", img["mem"], img["entries"]) for img in found]


def program_hash(mem):
    """FNV-1a 64 over the program's words (lower, upper per pair, from micro address 0 up to its last pair)."""
    h = 0xCBF29CE484222325
    for k in range(max(mem) + 1):
        for w in mem.get(k, (0, 0)):
            for b in struct.pack("<I", w):
                h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def lower_vu1(p):
    """VU1's lower instructions besides the VU0 translator's; False when it is not one of them."""
    w = p.lo
    if p.up >> 31 & 1:
        return False
    op = (w >> 25) & 0x7F
    it, is_, imm11 = (w >> 16) & 31, (w >> 11) & 31, w & 0x7FF
    simm11 = imm11 - 0x800 if imm11 & 0x400 else imm11
    dest = vu0.dest_of(w)
    if op == 0x00:  # LQ.dest ft, imm(is)
        if it:
            p.lbody.append(f"Vec l = vf[{it}]; vu1Lq(io, l, vi[{is_}] + {simm11}, {dest});")
            p.lwrites.add(it)
            p.commit.insert(0, f"vf[{it}] = l;")
        return True
    if op == 0x01:  # SQ.dest fs, imm(it)
        p.lbody.append(f"vu1Sq(io, vf[{is_}], vi[{it}] + {simm11}, {dest});")
        return True
    if op == 0x04:  # ILW.dest it, imm(is): the field's low 16 bits
        if it:
            p.lbody.append(f"const uint32_t iNext = vu1Ilw(io, vi[{is_}] + {simm11}, {dest});")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if op == 0x05:  # ISW.dest it, imm(is)
        p.lbody.append(f"vu1Isw(io, vi[{it}], vi[{is_}] + {simm11}, {dest});")
        return True
    if op == 0x16:  # FSAND it, imm12: the status flags and'ed with the value (Asura's programs; the whole program then
        # runs the exact, flag-setting arithmetic: emit_program)
        imm12 = ((w >> 21) & 1) << 11 | (w & 0x7FF)
        p.reads_status = True
        if it:
            p.lbody.append(f"const uint32_t iNext = ctx->vu0_status & 0x{imm12:03x}u;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if op == 0x10:  # FCEQ: vi1 = 1 when the clip flags equal the 24-bit value
        p.lbody.append(f"const uint32_t iNext = ((ctx->vu0_clip_flags & 0xFFFFFFu) == 0x{w & 0xFFFFFF:06x}u) ? 1u : 0u;")
        p.commit.insert(0, "vi[1] = iNext;")
        return True
    if op == 0x13:  # FCOR: vi1 = 1 when the clip flags or'ed with the value are all set
        p.lbody.append(f"const uint32_t iNext = (((ctx->vu0_clip_flags | 0x{w & 0xFFFFFF:06x}u) & 0xFFFFFFu) == 0xFFFFFFu) ? 1u : 0u;")
        p.commit.insert(0, "vi[1] = iNext;")
        return True
    if op == 0x11:  # FCSET: the clip flags set to the value
        p.commit.append(f"ctx->vu0_clip_flags = 0x{w & 0xFFFFFF:06x}u;")
        return True
    if op == 0x1C:  # FCGET it: the last two clip judgements (12 bits)
        if it:
            p.lbody.append("const uint32_t iNext = ctx->vu0_clip_flags & 0xFFFu;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if op in (0x2C, 0x2D, 0x2E, 0x2F):  # IBLTZ, IBGTZ, IBLEZ, IBGEZ: vi[is] as a signed 16-bit value
        rel = {0x2C: "<", 0x2D: ">", 0x2E: "<=", 0x2F: ">="}[op]
        p.branch = (f"static_cast<int16_t>(vi[{is_}]) {rel} 0", p.pc + 8 + simm11 * 8)
        return True
    if op in (0x24, 0x25):  # JR is / JALR it, is: to vi[is] (in pairs); JALR's return address past the delay slot
        if op == 0x25 and it:
            p.lbody.append(f"const uint32_t iNext = 0x{(p.pc + 16) // 8:x}u;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        p.lbody.append(f"const uint32_t jumpTo = (vi[{is_}] * 8u) & 0x3FFFu;")
        p.branch = ("true", "jumpTo")
        p.returns = op == 0x25
        return True
    if op == 0x21:  # BAL it, target: the return address (in pairs) past the delay slot
        if it:
            p.lbody.append(f"const uint32_t iNext = 0x{(p.pc + 16) // 8:x}u;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        p.branch = ("true", p.pc + 8 + simm11 * 8)
        p.returns = True
        return True
    if op != 0x40 or (w & 0x3F) < 0x3C:
        return False
    sp = ((w >> 4) & 0x7C) | (w & 3)
    fsf = (w >> 21) & 3
    if sp in (0x40, 0x41):  # RNEXT / RGET.dest ft, R: R (a float in [1, 2)) into the fields; RNEXT steps R's generator first
        step = ("const uint32_t rBits = ((ctx->vu0_r << 1) ^ ((ctx->vu0_r >> 4) & 1u) ^ ((ctx->vu0_r >> 22) & 1u)) & 0x7FFFFFu;"
                if sp == 0x40 else "const uint32_t rBits = ctx->vu0_r & 0x7FFFFFu;")
        p.lbody.append(step)
        if sp == 0x40:
            p.commit.append("ctx->vu0_r = rBits;")
        if it:
            p.lbody.append(f"Vec l = vf[{it}]; for (int k = 0; k < 4; ++k) if (fieldOn({dest}, k)) l.u[k] = 0x3F800000u | rBits;")
            p.lwrites.add(it)
            p.commit.insert(0, f"vf[{it}] = l;")
        return True
    if sp in (0x42, 0x43):  # RINIT / RXOR R, fs.fsf: R set to, or xor'ed with, the field's mantissa bits
        op_ = "=" if sp == 0x42 else "^="
        p.lbody.append(f"const uint32_t rField = vf[{is_}].u[{fsf}] & 0x7FFFFFu;")
        p.commit.append(f"ctx->vu0_r {op_} rField;")
        return True
    if sp == 0x34:  # LQI.dest ft, (is++)
        if it:
            p.lbody.append(f"Vec l = vf[{it}]; vu1Lq(io, l, vi[{is_}], {dest});")
            p.lwrites.add(it)
            p.commit.insert(0, f"vf[{it}] = l;")
        if is_:
            p.lbody.append(f"const uint32_t incNext = (vi[{is_}] + 1u) & 0xFFFFu;")
            p.commit.insert(0, f"vi[{is_}] = incNext;")
        return True
    if sp == 0x35:  # SQI.dest fs, (it++)
        p.lbody.append(f"vu1Sq(io, vf[{is_}], vi[{it}], {dest});")
        if it:
            p.lbody.append(f"const uint32_t incNext = (vi[{it}] + 1u) & 0xFFFFu;")
            p.commit.insert(0, f"vi[{it}] = incNext;")
        return True
    if sp == 0x36:  # LQD.dest ft, (--is)
        p.lbody.append(f"const uint32_t decNext = (vi[{is_}] - 1u) & 0xFFFFu;")
        if it:
            p.lbody.append(f"Vec l = vf[{it}]; vu1Lq(io, l, decNext, {dest});")
            p.lwrites.add(it)
            p.commit.insert(0, f"vf[{it}] = l;")
        if is_:
            p.commit.insert(0, f"vi[{is_}] = decNext;")
        return True
    if sp == 0x37:  # SQD.dest fs, (--it)
        p.lbody.append(f"const uint32_t decNext = (vi[{it}] - 1u) & 0xFFFFu;")
        p.lbody.append(f"vu1Sq(io, vf[{is_}], decNext, {dest});")
        if it:
            p.commit.insert(0, f"vi[{it}] = decNext;")
        return True
    if sp == 0x3C:  # MTIR it, fs.fsf: the field's low 16 bits
        if it:
            p.lbody.append(f"const uint32_t iNext = vf[{is_}].u[{fsf}] & 0xFFFFu;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if sp == 0x3E:  # ILWR.dest it, (is)
        if it:
            p.lbody.append(f"const uint32_t iNext = vu1Ilw(io, vi[{is_}], {dest});")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if sp == 0x3F:  # ISWR.dest it, (is)
        p.lbody.append(f"vu1Isw(io, vi[{it}], vi[{is_}], {dest});")
        return True
    if sp == 0x64:  # MFP.dest ft, P
        p.reads_p = True
        if it:
            p.lbody.append(f"Vec l = vf[{it}]; for (int k = 0; k < 4; ++k) if (fieldOn({dest}, k)) l.u[k] = pBits;")
            p.lwrites.add(it)
            p.commit.insert(0, f"vf[{it}] = l;")
        return True
    if sp == 0x68:  # XTOP it
        if it:
            p.lbody.append("const uint32_t iNext = io.top & 0x3FFu;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if sp == 0x69:  # XITOP it
        if it:
            p.lbody.append("const uint32_t iNext = io.itop & 0x3FFu;")
            p.commit.insert(0, f"vi[{it}] = iNext;")
        return True
    if sp == 0x6C:  # XGKICK is: the GIF packet at that address (sent now: the program has written it)
        p.lbody.append(f"io.kick(io, vi[{is_}] & 0x3FFu);")
        return True
    if sp == 0x7B:  # WAITP
        p.waitp = True
        return True
    if sp in EFU:
        _name, latency, expr = EFU[sp]
        p.lbody.append(f"const uint32_t pNext = {expr.format(s=f'vf[{is_}]', f=f'vf[{is_}].u[{fsf}]')};")
        p.p_issue = latency
        return True
    return False


def translate(mem, entries):
    """Every pair reachable from the entries (byte addresses)."""
    pairs, todo = {}, list(entries)
    finals = {idx * 8 + 8 for idx, (lo, up) in mem.items() if up >> 30 & 1}
    while todo:
        pc = todo.pop()
        stop_at = None  # an unconditional branch's delay slot: the last pair of this run
        while pc not in pairs:
            idx = pc // 8
            if idx not in mem:
                if idx > max(mem):
                    break  # the padding after a program's last E bit runs off its end (Vu1mp_drawtris): a fault there
                raise ValueError(f"pc 0x{pc:x} outside the image")
            lo, up = mem[idx]
            p = vu0.Pair(pc, lo, up)
            vu0.upper_insn(p)
            if not lower_vu1(p):
                vu0.lower_insn(p)
            if p.uwrites & p.lwrites:
                raise ValueError(f"pair 0x{pc:x}: upper and lower write the same register")
            if p.branch and isinstance(p.branch[1], int):
                p.branch = (p.branch[0], p.branch[1] & 0x3FFF)  # micro memory is 16 KB: a branch's target wraps
            pairs[pc] = p
            if p.branch:
                if isinstance(p.branch[1], int):
                    todo.append(p.branch[1])
                if getattr(p, "returns", False):
                    todo.append(pc + 16)  # where the subroutine returns (JR)
                if p.branch[0] == "true":
                    stop_at = pc + 8
                else:
                    todo.append(pc + 16)
            if p.end:
                todo.append(pc + 8)
                break
            if pc in finals or pc == stop_at:
                break
            pc += 8
    return pairs


_VF = re.compile(r"vf\[(\d+)\]")


def vf_reads(p):
    """The VF registers (and ACC as 32) a pair's instructions read: every vf[n] in its bodies but a destination's copy
    ("Vec u = vf[n];" / "Vec l = vf[n];": kept for its other fields), and ACC when an upper operation reads it."""
    out = set()
    for b in p.ubody + p.lbody:
        expr = re.sub(r"^Vec [ula] = (vf\[\d+\]|acc);", "", b.strip())
        out |= {int(n) for n in _VF.findall(expr)}
        if re.search(r"\(ctx, [ua], acc,|\(\w+, acc,", expr):
            out.add(32)
    out.discard(0)
    return out


def fmac_writes(p):
    """The registers an upper (FMAC) operation writes: its committed VF registers, and ACC (32)."""
    out = set()
    for c in p.commit:
        m = re.match(r"vf\[(\d+)\] = u;", c)
        if m:
            out.add(int(m.group(1)))
        if c.startswith("acc = a"):
            out.add(32)
    out.discard(0)
    return out


def flag_needs(pairs, finals, readers, kill, direct, window=12):
    """Where the flags must be kept, as (pipe writes per kind, fast-path flag settings).

    A reader (FMAND / FMEQ / FMOR, FSAND, FCAND / FCEQ / FCOR / FCGET) takes its pipe's slot of 4 cycles back, written
    by one of the few pairs before it: a kind's pipe is written only in the pairs up to `window` steps before one of its
    readers along the program's paths (branches after their delay slot, a JR to any subroutine return). The flags a
    pipe write copies (ctx's MAC and status, which each fast FMAC operation sets) are then live back to the last
    operation that set them: those operations keep their fastFlags, the others drop it. Wherever a program can stop
    (its end, a fault, a run-away guard) the flags are live: the next program, or the EE, may read them."""
    returns = {pc + 16 for pc, p in pairs.items() if getattr(p, "returns", False)}
    succ = {}
    for pc in pairs:
        out = set()
        prev = pairs.get(pc - 8)
        if pc in finals:
            out.add(None)
        if prev is not None and prev.branch:
            cond, target = prev.branch
            if isinstance(target, str):
                out |= {r for r in returns if r in pairs}
                out.add(None)
            else:
                out.add(target if target in pairs else None)
                if target <= pc:
                    out.add(None)
            if cond != "true":
                out.add(pc + 8 if pc + 8 in pairs else None)
        elif pc not in finals:
            out.add(pc + 8 if pc + 8 in pairs else None)
        succ[pc] = out
    pred = {pc: set() for pc in pairs}
    for pc, out in succ.items():
        for t in out:
            if t is not None:
                pred[t].add(pc)
    pipes = {}
    for kind, reads in readers.items():
        need, edge = set(), set(reads)
        need |= edge
        for _ in range(window):
            edge = {q for r in edge for q in pred[r]} - need
            need |= edge
        pipes[kind] = need
    uses = set().union(*pipes.values()) if pipes else set()
    live_in = {pc: True for pc in pairs}  # (from all live down to the fixed point: never less than needed)
    while True:
        changed = False
        for pc in sorted(pairs, reverse=True):
            out = any(t is None or live_in[t] for t in succ[pc])
            after = pc in uses or out
            now = pc in direct or (after and pc not in kill)
            if now != live_in[pc]:
                live_in[pc] = now
                changed = True
        if not changed:
            break
    flags = {pc for pc in kill if pc in uses or any(t is None or live_in[t] for t in succ[pc])}
    return pipes, flags


def emit_program(name, mem, labels, lines, full=None):
    """One program as straight-line C++: a label per pair, jumps only at branches (after their delay slot), Q's and P's
    latencies checked where they are read. Programs that never read the MAC flags use the flag-free arithmetic
    (cod5_vu1.h, fast_*)."""
    size = (max(mem) + 1) * 8
    # Every pair is an entry: Asura starts its programs (MSCAL) at many places inside an image, set at run time.
    base_entries = ({0} | {idx * 8 + 16 for idx, (lo, up) in mem.items() if up >> 30 & 1 and idx * 8 + 16 < size}
                    | {pc for pc in labels if pc < size})
    entries = sorted(base_entries | ({idx * 8 for idx in mem} if ALL_ENTRIES else set()))
    pairs = translate(mem, entries)
    uses_mac = any(p.reads_mac for p in pairs.values())
    uses_p = any(getattr(p, "reads_p", False) or getattr(p, "p_issue", None) or getattr(p, "waitp", False)
                 for p in pairs.values())
    dynamic = any(p.branch and isinstance(p.branch[1], str) for p in pairs.values())
    finals = {pc + 8 for pc, p in pairs.items() if p.end}
    # The MAC flags are read only by FMAND / FMEQ / FMOR, from the pair 4 cycles back: only the pairs up to 5 before a
    # read need the exact (flag-setting) arithmetic, the rest take the fast path. Where a branch, an entry or a
    # subroutine's return lands inside such a window, which pair ran 4 cycles back is not known here: the whole
    # program stays exact. (A JR's target is a subroutine's return, past a BAL / JALR, counted as a target: BoF's
    # programs jump through vi1 only, set by BAL vi1.)
    # The flags a pair reads (FMAND / FMEQ / FMOR: the MAC flags 4 pairs back; FSAND 0x2 in Asura's programs: the sign
    # flag of a recent result) need the exact, flag-setting arithmetic only in the pairs just before it: the rest take
    # the fast path. Where a branch or a subroutine's return lands inside such a window, which pair ran just before is
    # not known here: the whole program stays exact. (Entries made only so a run-time MSCAL can start anywhere do not
    # count: a call starting inside a window would see the flags the program before it left.)
    # The flags a program reads (FMAND / FMEQ / FMOR: the MAC flags 4 pairs back; FSAND 0x2: the status's sign) are
    # its fields' zero and sign bits in Asura's programs (clip and facing tests). Every pair stays on the fast path and
    # each fast FMAC operation sets those bits (cod5_vu1.h's fastFlags: MAC Z and S of the fields written, the status's
    # Z / S and their sticky copies); underflow and overflow, which the fast path does not see, read as clear.
    track_flags = uses_mac or any(getattr(q, "reads_status", False) for q in pairs.values())
    exact = set()
    fast = re.compile(r"\b(add|sub|mul|madd|msub)\(ctx, ")
    convert = re.compile(r"\b(itof|ftoi)\(")  # (cod5_vu1.h's fast_itof / fast_ftoi)
    sign_op = re.compile(r"\bfast_(?:add|sub|mul|madd|msub)\((\w+),.*,\s*(\d+)\);\s*$")
    first_line = len(lines)
    lines += [f"    uint32_t cod5_vu1_{name}(R5900Context *ctx, Vu1Io &io, uint32_t pc)", "    {",
              "        Vec *vf = ctx->vu0_vf;", "        Vec &acc = ctx->vu0_acc;", "        uint32_t *vi = ctx->vi;",
              "        uint32_t q = ctx->vu0_q_bits, qPending = 0, qReadyAt = 0;", "        bool qWaiting = false;",
              "        uint32_t cycle = 0, branchTo = 0, next = 0;", "        bool branchSet = false;"]
    # FMAC stalls (programs that use Q): a pair reading a VF register or ACC written by an FMAC operation less than 4
    # cycles before waits for it, as the VU does; the cycle count then moves Q's landing as on the hardware (Asura's
    # projections multiply by Q a fixed number of pairs after a DIV, counting the stalls between).
    model_stalls = any(q.reads_q or q.q_issue for q in pairs.values())
    if model_stalls:
        lines += ["        uint32_t ready[33] = {};"]
    if uses_p:
        lines += ["        uint32_t pBits = ctx->vu0_p_bits, pPending = 0, pReadyAt = 0;", "        bool pWaiting = false;"]
    if uses_mac:
        lines += ["        uint32_t macPipe[4] = {ctx->vu0_mac, ctx->vu0_mac, ctx->vu0_mac, ctx->vu0_mac};"]
    # The clip flags as the lower instructions see them (FCGET, FCAND, FCEQ, FCOR): a CLIP's judgement lands 4 cycles
    # after it, like the MAC flags. Asura clips two vertices two pairs apart and reads the flags after each: read at
    # once, the first read took the second vertex's judgement (sky faces clipped to slivers).
    reads_clip = lambda q: any("ctx->vu0_clip_flags" in b and "iNext" in b for b in q.lbody)
    uses_clip = any(reads_clip(q) for q in pairs.values())
    if uses_clip:
        lines += ["        uint32_t clipPipe[4] = {ctx->vu0_clip_flags, ctx->vu0_clip_flags, ctx->vu0_clip_flags, "
                  "ctx->vu0_clip_flags};"]
    # The status flags as FSAND sees them: 4 cycles late, like the MAC flags. Asura's clipper sets the sign of Q with
    # ADDq.w vf0 and computes -Q the pair after; its FSAND four pairs on reads Q's sign. Read at once it took -Q's,
    # chose the wrong side of each edge and left sky faces as slivers of stale vertices.
    reads_status = lambda q: any("ctx->vu0_status" in b and "iNext" in b for b in q.lbody)
    uses_status = any(reads_status(q) for q in pairs.values())
    if uses_status:
        lines += ["        uint32_t statusPipe[4] = {ctx->vu0_status, ctx->vu0_status, ctx->vu0_status, ctx->vu0_status};"]
    # Where the flag pipes are written and the fast operations set the flags (flag_needs).
    readers = {}
    if uses_mac:
        readers["mac"] = {pc for pc, q in pairs.items() if q.reads_mac}
    if uses_clip:
        readers["clip"] = {pc for pc, q in pairs.items() if reads_clip(q)}
    if uses_status:
        readers["status"] = {pc for pc, q in pairs.items() if reads_status(q)}
    kill = {pc for pc, q in pairs.items() if any(sign_op.search(convert.sub(lambda m: f"fast_{m.group(1)}(",
                                                                              fast.sub(lambda m: f"fast_{m.group(1)}(", b)))
                                                 for b in q.ubody)}
    direct = {pc for pc, q in pairs.items()
              if any(("vu0_mac" in b or "vu0_status" in b) and not (uses_status and reads_status(q) and "iNext" in b)
                     for b in q.lbody + q.ubody + q.commit)}
    pipes, flag_sets = flag_needs(pairs, finals, readers, kill, direct)
    if full:
        lines.append(f"        if (io.trace) return cod5_vu1_{full}(ctx, io, pc);")
    lines += ["        switch (pc)", "        {"]
    for e in (sorted(base_entries) if full else entries):
        if e in pairs:
            lines.append(f"        case 0x{e:x}u: goto L_{e:x};")
    if full:
        lines += [f"        default: io.slow = pc; return cod5_vu1_{full}(ctx, io, pc);", "        }"]
    else:
        lines += ["        default: io.fault = pc; return pc;", "        }"]
    if dynamic:
        lines += ["    dispatch:", "        switch (branchTo)", "        {"]
        # (In the tight one: the subroutine returns, and the starts listed: Asura's jump tables land on those.)
        returns = {pc + 16 for pc, p in pairs.items() if getattr(p, "returns", False)}
        for pc in sorted(pairs):
            if not full or pc in returns or pc in base_entries:
                lines.append(f"        case 0x{pc:x}u: goto L_{pc:x};")
        if full:
            # (Q and P as they would be at the end; the flag pipes start again from the flags.)
            lines += ["        default:", "            if (qWaiting) q = qPending;", "            ctx->vu0_q_bits = q;"]
            if uses_p:
                lines += ["            if (pWaiting) pBits = pPending;", "            ctx->vu0_p_bits = pBits;"]
            lines += ["            io.cycles += cycle; io.slow = branchTo;",
                      f"            return cod5_vu1_{full}(ctx, io, branchTo);", "        }"]
        else:
            lines += ["        default: io.fault = branchTo; next = branchTo; goto finish;", "        }"]
    commit_in_upper = lambda c: c.startswith("acc") or "= u;" in c or c.startswith("ctx->vu0_clip_flags")
    order = sorted(pairs)
    for k, pc in enumerate(order):
        p = pairs[pc]
        lines.append(f"    L_{pc:x}:")
        lines.append("    {")
        if not full:  # (the tight translation hands a traced call to the full one)
            lines.append(f"        if (io.trace) vu1TracePair(io, ctx, 0x{pc:x}u, cycle, q);")
        if model_stalls:
            reads = vf_reads(p)
            if reads:
                # (nested: std::max of a list was a call, not inlined, ~9000 times)
                expr = "cycle"
                for r in sorted(reads):
                    expr = f"std::max({expr}, ready[{r}])"
                # A stall skips cycles no pair writes: the flag pipes' slots of those cycles take the flags as they
                # stand (a reader 4 cycles after a stall must see them, not the slot's value from 4 cycles earlier).
                # Codename: Forager's clipper (0x47e08c, FCGET at 0x1c18 after a stall on ACC at 0x1c08) read its
                # second CLIP's judgment missing and split every re-queued triangle again, without end.
                fills = [k for k, used in (("mac", uses_mac), ("clip", uses_clip), ("status", uses_status))
                         if used and pc in pipes[k]]
                if fills:
                    lines.append("        const uint32_t stallFrom = cycle;")
                lines.append(f"        cycle = {expr};")
                if fills:
                    src = {"mac": "ctx->vu0_mac", "clip": "ctx->vu0_clip_flags", "status": "ctx->vu0_status"}
                    body = " ".join(f"{k}Pipe[s & 3] = {src[k]};" for k in fills)
                    lines.append(f"        for (uint32_t s = stallFrom; s < cycle && s < stallFrom + 4u; ++s) {{ {body} }}")
        if p.waitq:
            lines.append("        if (qWaiting) { q = qPending; qWaiting = false; }")
        elif p.reads_q or p.q_issue:
            lines.append("        if (qWaiting && cycle >= qReadyAt) { q = qPending; qWaiting = false; }")
        if getattr(p, "waitp", False):
            lines.append("        if (pWaiting) { pBits = pPending; pWaiting = false; }")
        elif getattr(p, "reads_p", False) or getattr(p, "p_issue", None):
            lines.append("        if (pWaiting && cycle >= pReadyAt) { pBits = pPending; pWaiting = false; }")
        if p.reads_mac:
            lines.append("        const uint32_t macSeen = macPipe[cycle & 3] & 0xFFFFu;")
        clip_read = uses_clip and reads_clip(p)
        if clip_read:
            lines.append("        const uint32_t clipSeen = clipPipe[cycle & 3];")
        status_read = uses_status and reads_status(p)
        if status_read:
            lines.append("        const uint32_t statusSeen = statusPipe[cycle & 3];")
        for b in p.lbody:
            if clip_read and "iNext" in b:
                b = b.replace("ctx->vu0_clip_flags", "clipSeen")
            if status_read and "iNext" in b:
                b = b.replace("ctx->vu0_status", "statusSeen")
            b = b.replace("; move(l, ", "; fastMove(l, ")  # (cod5_vu1.h: one 128-bit blend)
            b = re.sub(r"\bdiv\(ctx, ", "fastDiv(ctx, ", b)  # (cod5_vu1.h: the host's divide where it is exact)
            lines.append("        " + b)
        if p.ubody:
            lines.append("        {")
            for b in p.ubody:
                if pc not in exact:
                    b = convert.sub(lambda m: f"fast_{m.group(1)}(", fast.sub(lambda m: f"fast_{m.group(1)}(", b))
                    if re.search(r"\bfast_(?:add|sub|mul|madd|msub)\(", b):  # broadcasts in a register (cod5_vu1.h Bc)
                        b = re.sub(r"\bbc\((vf\[\d+\]|acc), (\d)\)", r"fastBc<\2>(\1)", b)
                        b = re.sub(r"\bbroadcast\(", "fastBroadcast(", b)
                    if track_flags:
                        m = sign_op.search(b)
                        if m and pc in flag_sets:
                            b += f" fastFlags(ctx, {m.group(1)}, {m.group(2)});"
                lines.append("            " + b)
            for c in p.commit:
                if commit_in_upper(c):
                    lines.append("            " + c)
            lines.append("        }")
        for c in p.commit:
            if not commit_in_upper(c):
                lines.append("        " + c)
        if p.q_issue:
            lines.append(f"        qPending = qNext; qWaiting = true; qReadyAt = cycle + {p.q_issue};")
        if getattr(p, "p_issue", None):
            lines.append(f"        pPending = pNext; pWaiting = true; pReadyAt = cycle + {p.p_issue};")
        if uses_mac and pc in pipes["mac"]:
            lines.append("        macPipe[cycle & 3] = ctx->vu0_mac;")
        if uses_clip and pc in pipes["clip"]:
            lines.append("        clipPipe[cycle & 3] = ctx->vu0_clip_flags;")
        if uses_status and pc in pipes["status"]:
            lines.append("        statusPipe[cycle & 3] = ctx->vu0_status;")
        if model_stalls:
            for r in sorted(fmac_writes(p)):
                lines.append(f"        ready[{r}] = cycle + 4;")
        lines.append("        ++cycle;")
        # This pair is the delay slot of the one before: its branch goes now.
        prev = pairs.get(pc - 8)
        if prev is not None and prev.branch:
            target = prev.branch[1]
            go = "goto dispatch;" if isinstance(target, str) else f"goto L_{target:x};"
            # A loop that runs away (bad data in VU memory) stops the program and says where (io.fault), rather than
            # holding the game: a backward or computed jump after 4 million cycles in one call.
            guard = ("if (cycle > 4000000u) { io.fault = 0x%xu; next = 0x%xu; goto finish; } " % (pc, pc + 8)
                     if isinstance(target, str) or target <= pc else "")
            lines.append(f"        if (branchSet) {{ branchSet = false; {guard}{go} }}")
        if p.branch:
            cond, target = p.branch
            to = target if isinstance(target, str) else f"0x{target:x}u"
            lines.append(f"        branchSet = {cond}; branchTo = {to};" if cond != "true" else f"        branchSet = true; branchTo = {to};")
        if pc in finals:
            lines.append(f"        next = 0x{pc + 8:x}u; goto finish;")
        elif k + 1 >= len(order) or order[k + 1] != pc + 8:
            if pc + 8 in pairs:
                lines.append(f"        goto L_{pc + 8:x};")
            else:
                lines.append(f"        io.fault = 0x{pc + 8:x}u; next = 0x{pc + 8:x}u; goto finish;")
        lines.append("    }")
    # vi0 is zero on the VU (nothing here writes it): read as the constant.
    for k in range(first_line, len(lines)):
        if "vi[0]" in lines[k] and "vi[0] =" not in lines[k]:
            lines[k] = lines[k].replace("vi[0]", "0u")
    lines += ["    finish:",
              "        if (qWaiting) q = qPending;",
              "        ctx->vu0_q_bits = q;"]
    if uses_p:
        lines += ["        if (pWaiting) pBits = pPending;", "        ctx->vu0_p_bits = pBits;"]
    lines += ["        io.cycles += cycle;",
              "        return next & 0x3FFFu;",
              "    }", ""]


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__, file=sys.stderr)
        return 2
    word, labels = elf(sys.argv[1])
    extra = {}
    if len(sys.argv) == 4 and os.path.exists(sys.argv[3]):
        for line in open(sys.argv[3]):
            line = line.split("#")[0].split()
            if len(line) == 2:
                extra.setdefault(line[0], set()).add(int(line[1], 16))
    lines = [
        "// Generated by tools/cod5_vu1_gen.py from SLUS_217.46 (the player's disc): do not edit, never commit.",
        '#include "cod5_vu1.h"',
        '#include <algorithm>',
        '#include "bozo/ops_vu0.h"',
        "",
        "namespace cod5::vu1",
        "{",
        "    using namespace bozo::vu0;",
        "",
    ]
    table, used, refused = [], {}, []
    for name, mem, entries in images(word, labels):
        if name in used:
            used[name] += 1
            name = f"{name}_{used[name]}"
        else:
            used[name] = 0
        for pc in extra.get(name, ()):
            entries[pc] = f"mscal_{pc:x}"
        try:
            body = []
            emit_program(name, mem, entries, body)
            if name in FAST:
                emit_program(f"{name}_fast", mem, entries, body, full=name)
        except ValueError as e:
            refused.append(f"{name}: {e}")
            continue
        lines += body
        words = []
        for k in range(max(mem) + 1):
            words += list(mem.get(k, (0, 0)))
        lines.append(f"    static const uint32_t words_{name}[] = {{")
        for k in range(0, len(words), 8):
            lines.append("        " + " ".join(f"0x{w:08x}u," for w in words[k:k + 8]))
        lines += ["    };", ""]
        table.append(f"        {{{max(mem) + 1}u, 0x{program_hash(mem):016x}ull, \"{name}\", cod5_vu1_{name}{'_fast' if name in FAST else ''}, words_{name}}},")
    for r in refused:
        print(f"cod5_vu1_gen: not translated: {r}", file=sys.stderr)
    lines += ["    const Program kPrograms[] = {"] + table + ["    };",
              "    const size_t kProgramCount = sizeof(kPrograms) / sizeof(kPrograms[0]);", "}", ""]
    open(sys.argv[2], "w", newline="\n").write("\n".join(lines))
    print(f"cod5_vu1_gen: {len(table)} programs translated, {len(refused)} refused")
    return 0


if __name__ == "__main__":
    sys.exit(main())
