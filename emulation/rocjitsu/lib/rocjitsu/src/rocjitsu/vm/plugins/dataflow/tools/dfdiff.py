import os
import sys, glob, json, collections
D = os.environ.get("KEEP") or os.path.join(os.environ["WORK"], "keep")
files = sorted(glob.glob(f"{D}/df/dataflow-d*.txt"))
# call order -> pass/fail from the emulated run of the same build (rj-plain.out) vs nolicm hardware reference
t = open(f"{D}/rjdf-plain.out").read(); run = json.loads(t[t.index('{"basis'):].split("\n")[0])
ref = {tuple(c["shls"]): c["delta"] for c in json.load(open(f"{D}/q-nolicm-6-31g.json"))["calls"]}
bad = [max(abs(x - y) for x, y in zip(c["delta"], ref[tuple(c["shls"])])) > 1e-12 for c in run["calls"]]
assert len(bad) == len(files), (len(bad), len(files))
def load(f):
    E, R = collections.Counter(), collections.Counter()
    for line in open(f):
        if line[0] == "E": _, w, r, reg, c = line.split(); E[(w, r, int(reg))] += int(c)
        elif line[0] == "R": _, s, l, reg, c = line.split(); R[(s, l, int(reg))] += int(c)
    return E, R
data = [load(f) for f in files]
for f, b, c in zip(files, bad, run["calls"]): print(f.split("/")[-1], "FAIL" if b else "ok  ", c["nprim"])
def only_fail(idx):
    F = [set(d[idx]) for d, b in zip(data, bad) if b]; P = [set(d[idx]) for d, b in zip(data, bad) if not b]
    allF = set.intersection(*F); anyP = set.union(*P)
    return allF - anyP, set.union(*F) - anyP
regname = lambda r: f"s{r-1024}" if r >= 1024 else f"v{r}"
for idx, tag in ((1, "RELOAD store->reload (dst vreg)"), (0, "EDGE producer->consumer (reg)")):
    inall, inany = only_fail(idx)
    print(f"\n== {tag}: in ALL failing & no passing: {len(inall)}; in some failing & no passing: {len(inany)}")
    uninit = sorted(k for k in inany if k[0] == "ffffff")
    if uninit: print("  !! reloads with NO prior store (uninitialized slot):", [(l, regname(r)) for _, l, r in uninit][:20])
    for k in sorted(inall, key=lambda k: (int(k[1], 16), int(k[0], 16)))[:60]:
        print(f"  {k[0]:>6} -> {k[1]:>6}  {regname(k[2])}")
