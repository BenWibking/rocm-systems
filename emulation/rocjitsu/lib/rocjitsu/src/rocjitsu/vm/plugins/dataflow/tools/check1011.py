import os
import json,sys
K=os.environ.get("KEEP") or os.path.join(os.environ["WORK"], "keep")
for b in ["6-31g","def2-svp"]:
    N=json.load(open(f"{K}/q-nolicm-{b}.json"))
    try: P=json.load(open(f"{K}/q-{sys.argv[1]}-{b}.json"))
    except Exception as e: print(b,"no result",e); continue
    m=max(max(abs(x-y) for x,y in zip(p["delta"],n["delta"])) for p,n in zip(P["calls"],N["calls"]) if p["l"]==[1,0,1,1])
    o=max(max(abs(x-y) for x,y in zip(p["delta"],n["delta"])) for p,n in zip(P["calls"],N["calls"]) if p["l"]!=[1,0,1,1])
    print(f"  {sys.argv[1]:>14} {b:>8}: (ps|pp) maxdiff {m:.3g}   others {o:.3g}   total err {P['err']:.3g}")
