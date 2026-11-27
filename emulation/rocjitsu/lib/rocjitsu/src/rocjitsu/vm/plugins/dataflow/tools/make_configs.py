#!/usr/bin/env python3
"""Write rocjitsu configs with the dataflow plugin enabled.

usage: make_configs.py <rocjitsu-source-dir> <outdir-prefix> [--one-cu] [plugin key=value ...]

Writes gfx90a_dataflow[_1cu]_<variant>.json for variants plain and nolicm, each
sending plugin output to <outdir-prefix>-<variant>/. --one-cu shrinks the MI210
topology to one shader engine with one CU, so work-queue kernels run their
tasks in a fixed order and traces from two builds line up.
"""
import copy, json, os, sys

src, prefix, *rest = sys.argv[1:]
one_cu = "--one-cu" in rest
extra = dict(kv.split("=", 1) for kv in rest if "=" in kv)

c = json.load(open(os.path.join(src, "configs", "gfx90a_mi210_kmd.json")))
if one_cu:
    c["vm"]["gpu"]["device"].update(num_shader_engines=1, num_cu_per_sh=1,
                                    num_shader_arrays_per_engine=1, simd_count=4)
    t = json.loads(json.dumps(c["topology"]).replace("se[0:8]", "se[0:1]")
                   .replace("cu[0:14]", "cu[0:1]").replace("[j*14+k]", "[j*1+k]"))
    for link in t["links"]:
        for r in link["for_ranges"]:
            if r["var_name"] in ("j", "k"):
                r["end"] = 1
    c["topology"] = t

for v in ("plain", "nolicm"):
    cc = copy.deepcopy(c)
    out = f"{prefix}-{v}"
    os.makedirs(out, exist_ok=True)
    cc["plugins"] = {"dataflow": {"kernel_filter": "rys_ejk_ip1_1011", "outdir": os.path.abspath(out), **extra}}
    cc["require_all_plugins"] = True
    name = f"gfx90a_dataflow{'_1cu' if one_cu else ''}_{v}.json"
    json.dump(cc, open(name, "w"), indent=1)
    print("wrote", name, "->", out)
