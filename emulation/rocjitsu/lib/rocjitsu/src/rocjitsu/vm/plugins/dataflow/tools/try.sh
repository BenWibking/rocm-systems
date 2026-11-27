#!/bin/bash
# usage: try.sh <name> [flags]  -- relink, run 6-31g and def2-svp, compare to nolicm reference
: "${WORK:?set WORK to the investigation workspace (venvs v102/, keep/, scripts)}"; KEEP=${KEEP:-$WORK/keep}; T=$(cd "$(dirname "$0")" && pwd); name=$1
$T/relink.sh "$@" || exit 1
for b in 6-31g def2-svp; do $T/run.sh $name $T/per_quartet.py $b 2>/dev/null | grep '^{"basis' > $KEEP/q-$name-$b.json; done
python3 $T/check1011.py $name
