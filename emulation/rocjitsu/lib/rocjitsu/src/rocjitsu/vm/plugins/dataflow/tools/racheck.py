#!/usr/bin/env python3
"""Check a register/slot assignment for interference, using liveness computed on
an earlier MIR snapshot and the assignment recovered from a later one.

  racheck.py regs  55.txt 58.txt   # VGPR vregs (after greedy) -> physregs (after rewriter)
  racheck.py slots 58.txt 61.txt   # spill slots before -> after stack-slot-coloring

Instructions are aligned by slot index (the "NNNB" prefix), which is preserved
by the virtual register rewriter and stack slot coloring.
Liveness is whole-register (lane-insensitive): a subregister def without
`undef` counts as a use + def, which is conservative.
"""
import re, sys, collections

SUBOFF = {}
for i in range(32):
    SUBOFF[f"sub{i}"] = (i, 1)
def suboff(name):
    if name in SUBOFF: return SUBOFF[name]
    parts = name.split("_")
    if all(p.startswith("sub") and p[3:].isdigit() for p in parts):
        idx = [int(p[3:]) for p in parts]
        return (idx[0], len(idx))
    raise ValueError(name)

def class_width(cls):
    m = re.search(r"(?:vreg|av|areg|sreg|sgpr)_(\d+)", cls)
    if m: return int(m.group(1)) // 32
    if cls in ("vgpr_32", "av_32", "agpr_32", "sgpr_32", "sreg_32"): return 1
    return None

PHYS_V = re.compile(r"\$((?:vgpr|agpr)\d+(?:_(?:vgpr|agpr)\d+)*)(?:_lo16|_hi16)?$")
def phys_units(name):
    """$vgpr4_vgpr5 -> {('v',4),('v',5)}; $agpr3 -> {('a',3)}; non-vector -> None"""
    m = PHYS_V.match(name)
    if not m: return None
    out = set()
    for p in m.group(1).split("_"):
        out.add((p[0], int(re.sub(r"\D", "", p))))
    return frozenset(out)

OPND = re.compile(
    r"(?P<flags>(?:(?:killed|dead|undef|implicit-def|implicit|early-clobber|renamable|internal|debug-use)\s+)*)"
    r"(?P<reg>%\d+|\$[a-z0-9_]+)(?P<sub>\.[a-z0-9_]+)?(?P<cls>:[a-z0-9_]+)?(?P<tied>\(tied-def \d+\))?")
SLOT = re.compile(r"%stack\.(\d+)")

def parse(path):
    blocks = collections.OrderedDict()   # name -> dict(succ=[], insts=[])
    cur = None
    for line in open(path):
        m = re.match(r"^\d+B\s+bb\.(\d+)", line)
        if m:
            cur = blocks.setdefault(f"bb.{m.group(1)}", {"succ": [], "insts": []}); continue
        if cur is None: continue
        s = line.strip()
        if s.startswith("successors:"):
            cur["succ"] = re.findall(r"%(bb\.\d+)", s.split(";")[0]); continue
        m = re.match(r"^(\d+)B\s+(.*)$", s)
        if not m: continue
        idx, text = int(m.group(1)), m.group(2)
        text = text.split(" :: ")[0]
        text = re.sub(r",\s*debug-location.*$", "", text)
        cur["insts"].append((idx, text))
    return blocks

def split_inst(text):
    """-> (opcode, [(role, flags, reg, sub, cls)]) role in {'def','use'}"""
    lhs, rhs = "", text
    # assignment: top-level ' = ' before the opcode
    m = re.match(r"^(.*?)\s=\s(.*)$", text)
    if m and not re.search(r"\b[A-Z][A-Z0-9_]{2,}\b", m.group(1)):   # no opcode on the left
        lhs, rhs = m.group(1), m.group(2)
    ops = []
    for o in OPND.finditer(lhs):
        ops.append(("def", o.group("flags"), o.group("reg"), o.group("sub"), o.group("cls")))
    mm = re.match(r"^(?:[a-z-]+\s+)*([A-Z][A-Za-z0-9_]*)\s*(.*)$", rhs)
    opcode, rest = (mm.group(1), mm.group(2)) if mm else (rhs.split()[0] if rhs else "", rhs)
    for o in OPND.finditer(rest):
        role = "def" if "implicit-def" in o.group("flags") else "use"
        ops.append((role, o.group("flags"), o.group("reg"), o.group("sub"), o.group("cls")))
    return opcode, ops, rest

# ---------------------------------------------------------------- items
# An "item" is the thing whose value must be preserved: a vreg (regs mode) or a
# stack slot (slots mode). Physical vector registers are also items in regs mode
# (with fixed assignment), so physical defs/uses participate.

WIDTH = {}
def collect_widths(blocks):
    for d in blocks.values():
        for idx, text in d["insts"]:
            for o in OPND.finditer(text):
                if o.group("reg").startswith("%") and o.group("cls"):
                    w = class_width(o.group("cls")[1:])
                    if w: WIDTH[o.group("reg")] = w

def lanes(reg, sub):
    """item ids touched by operand: vreg lanes (reg,k) or physical units ('$',kind,n)."""
    if reg.startswith("%"):
        if sub:
            off, n = suboff(sub[1:]); return [(reg, off + i) for i in range(n)]
        return [(reg, k) for k in range(WIDTH.get(reg, 1))]
    u = phys_units(reg)
    return [("$",) + x for x in sorted(u)] if u else []

def inst_items_regs(text):
    opc, ops, _ = split_inst(text)
    defs, uses = [], []
    for role, flags, reg, sub, cls in ops:
        ids = lanes(reg, sub)
        if not ids: continue
        if role == "def":
            for i in ids: defs.append((i, None, cls, "dead" in flags))
        elif "undef" not in flags:
            uses.extend(ids)
    return opc, defs, uses

def inst_items_slots(text):
    opc, ops, rest = split_inst(text)
    defs, uses = [], []
    for m in SLOT.finditer(text):
        sl = f"%stack.{m.group(1)}"
        if "_SAVE" in opc: defs.append((sl, None, None, False))
        elif "_RESTORE" in opc: uses.append(sl)
    return opc, defs, uses


SSPILL = re.compile(r"SI_SPILL_S(\d+)_(SAVE|RESTORE)")
def inst_items_sgprlanes(text):
    m = SSPILL.search(text); sl = SLOT.search(text)
    if not m or not sl: return None, [], []
    ids = [(f"%stack.{sl.group(1)}", k) for k in range(int(m.group(1)) // 32)]
    if m.group(2) == "SAVE": return m.group(0), [(i, None, None, False) for i in ids], []
    return m.group(0), [], ids

LANEOP = re.compile(r"(SI_SPILL_S32_TO_VGPR|SI_RESTORE_S32_FROM_VGPR) (?:killed )?\$?[%\w]+(?::\w+)?, (\d+)|(SI_SPILL_S32_TO_VGPR|SI_RESTORE_S32_FROM_VGPR) .*?(%\d+|\$vgpr\d+)(?::vgpr_32)?, (\d+)")
def assignment_sgprlanes(A, B):
    seq = [(idx, text) for d in B.values() for idx, text in d["insts"]]   # textual order
    pos = {idx: i for i, (idx, _) in enumerate(seq)}
    def lane_of(bt):
        x = re.search(r"SI_SPILL_S32_TO_VGPR (?:killed )?\$\w+, (\d+), (?:killed )?(%\d+|\$vgpr\d+)", bt)
        if x: return (x.group(2), int(x.group(1)))
        x = re.search(r"SI_RESTORE_S32_FROM_VGPR (?:killed )?(%\d+|\$vgpr\d+)(?::vgpr_32)?, (\d+)", bt)
        if x: return (x.group(1), int(x.group(2)))
        return None
    asg, amb = {}, {}
    for d in A.values():
        for idx, text in d["insts"]:
            m = SSPILL.search(text); sl = SLOT.search(text)
            if not m or not sl: continue
            n = int(m.group(1)) // 32
            if idx not in pos: amb[(sl.group(1), idx)] = "no aligned inst"; continue
            lanes_ = []
            for bi, bt in seq[pos[idx]:]:
                ln = lane_of(bt)
                if ln is None:
                    if lanes_: break
                    continue
                lanes_.append(ln)
                if len(lanes_) == n: break
            if len(lanes_) != n: amb[(sl.group(1), idx)] = lanes_; continue
            for k, ln in enumerate(lanes_):
                key = (f"%stack.{sl.group(1)}", k)
                if key in asg and asg[key] != frozenset([ln]): amb[key] = (sorted(asg[key]), ln)
                asg[key] = frozenset([ln])
    return asg, amb

def liveness(blocks, items_fn):
    info = {}
    for b, d in blocks.items():
        gen, kill = set(), set()
        for idx, text in d["insts"]:
            _, defs, uses = items_fn(text)
            for u in uses:
                if u not in kill: gen.add(u)
            for name, sub, cls, dead in defs:
                if sub is None: kill.add(name)
        info[b] = (gen, kill)
    live_in = {b: set() for b in blocks}; live_out = {b: set() for b in blocks}
    changed = True
    while changed:
        changed = False
        for b in reversed(list(blocks)):
            out = set()
            for s in blocks[b]["succ"]: out |= live_in.get(s, set())
            gen, kill = info[b]
            inn = gen | (out - kill)
            if out != live_out[b] or inn != live_in[b]:
                live_out[b], live_in[b] = out, inn; changed = True
    return live_in, live_out

def assignment_regs(A, B):
    """vreg -> frozenset of units, from aligned operands."""
    bidx = {}
    for d in B.values():
        for idx, text in d["insts"]: bidx[idx] = text
    asg = collections.defaultdict(collections.Counter)
    width = {}
    for d in A.values():
        for idx, text in d["insts"]:
            if idx not in bidx: continue
            _, opsA, _ = split_inst(text); _, opsB, _ = split_inst(bidx[idx])
            if len(opsA) != len(opsB): continue
            for (ra, fa, rega, suba, clsa), (rb, fb, regb, subb, clsb) in zip(opsA, opsB):
                if not rega.startswith("%"): continue
                u = phys_units(regb)
                if u is None: continue
                w = class_width(clsa[1:]) if clsa else None
                if w: width[rega] = w
                off = suboff(suba[1:])[0] if suba else 0
                kinds = {k for k, _ in u}; base = min(n for _, n in u) - off
                asg[rega][(kinds.pop(), base)] += 1
    out, ambiguous = {}, {}
    for v, c in asg.items():
        (kind, base), _ = c.most_common(1)[0]
        if len(c) > 1: ambiguous[v] = dict(c)
        out[v] = frozenset((kind, base + i) for i in range(width.get(v, 1)))
    return out, ambiguous

def assignment_slots(A, B):
    bidx = {}
    for d in B.values():
        for idx, text in d["insts"]: bidx[idx] = text
    asg = collections.defaultdict(collections.Counter)
    for d in A.values():
        for idx, text in d["insts"]:
            if idx not in bidx: continue
            sa = SLOT.findall(text); sb = SLOT.findall(bidx[idx])
            for x, y in zip(sa, sb): asg[f"%stack.{x}"][y] += 1
    out, amb = {}, {}
    for s, c in asg.items():
        out[s] = frozenset([("slot", int(c.most_common(1)[0][0]))])
        if len(c) > 1: amb[s] = dict(c)
    return out, amb

def check(mode, fa, fb):
    A, B = parse(fa), parse(fb)
    collect_widths(A)
    items_fn = {"regs": inst_items_regs, "slots": inst_items_slots, "sgprlanes": inst_items_sgprlanes}[mode]
    asg, amb = {"regs": assignment_regs, "slots": assignment_slots, "sgprlanes": assignment_sgprlanes}[mode](A, B)
    def units(name):
        if mode != "regs": return asg.get(name, frozenset())
        if name[0] == "$": return frozenset([name[1:]])
        reg, k = name
        if reg not in asg: return frozenset()
        base = sorted(asg[reg])
        return frozenset([base[k]]) if k < len(base) else frozenset()
    print(f"{mode}: {len(asg)} items assigned; {len(amb)} with inconsistent assignment")
    for k, v in list(amb.items())[:10]: print("  AMBIGUOUS", k, v)
    live_in, live_out = liveness(A, items_fn)
    entry = next(iter(A)); bad = [v for v in live_in[entry] if (v[0] != "$" if mode == "regs" else True)]
    print(f"live-in at {entry}: {len(bad)} non-physical items", bad[:8])
    # forward: lanes possibly holding a defined value
    preds = collections.defaultdict(list)
    for b, d in A.items():
        for t in d["succ"]: preds[t].append(b)
    dset = {b: set() for b in A}
    for b, d in A.items():
        for idx, text in d["insts"]:
            for name, *_ in items_fn(text)[1]: dset[b].add(name)
    av_in = {b: set() for b in A}; av_out = {b: set(dset[b]) for b in A}
    changed = True
    while changed:
        changed = False
        for b in A:
            inn = set().union(*[av_out[p] for p in preds[b]]) if preds[b] else set()
            out = inn | dset[b]
            if inn != av_in[b] or out != av_out[b]: av_in[b], av_out[b] = inn, out; changed = True
    conflicts = []
    for b, d in A.items():
        firstdef = {}
        for pos, (idx, text) in enumerate(d["insts"]):
            for name, *_ in items_fn(text)[1]: firstdef.setdefault(name, pos)
        pos = len(d["insts"])
        live = set(live_out[b])
        for idx, text in reversed(d["insts"]):
            pos -= 1
            opc, defs, uses = items_fn(text)
            # 'live' == live after this instruction
            src = set()
            m = re.match(r"^(%\d+)(?:\.\w+)?(?::\S+)? = COPY (?:killed )?(%\d+|\$\w+)", text)
            if m: src = set(x for x in lanes(m.group(2), None))
            for name, sub, cls, dead in defs:
                du = units(name)
                if not du: continue
                for v in live:
                    if v == name or v in src: continue
                    if not (v in av_in[b] or firstdef.get(v, 1 << 30) < pos): continue
                    if du & units(v):
                        conflicts.append((idx, b, name, v, sorted(du & units(v)), text))
            for name, sub, cls, dead in defs:
                if sub is None: live.discard(name)
            live |= set(uses)
    conflicts.sort()
    print(f"{len(conflicts)} conflicts")
    for c in conflicts[:40]:
        idx, b, dn, lv, u, text = c
        print(f"  {idx}B {b}: def {dn} {sorted(units(dn))[:4]} clobbers live {lv} {sorted(units(lv))[:4]}  :: {text[:150]}")
    return conflicts

if __name__ == "__main__":
    check(sys.argv[1], sys.argv[2], sys.argv[3])
