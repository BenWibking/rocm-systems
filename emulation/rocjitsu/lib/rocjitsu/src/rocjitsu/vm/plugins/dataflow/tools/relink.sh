#!/bin/bash
# usage: relink.sh <name> [extra link flags...]  -> keep/inst-<name> = inst-plain with libgvhf_rys.so relinked
: "${WORK:?set WORK to the investigation workspace (venvs v102/, keep/, scripts)}"; KEEP=${KEEP:-$WORK/keep}; K=$KEEP; name=$1; shift
rm -rf $K/inst-$name; cp -a $K/inst-plain $K/inst-$name
out=$K/inst-$name/lib/python3.11/site-packages/gpu4pyscf/lib/libgvhf_rys.so
cd $K/bt-plain/gvhf-rys
orig=$(grep -oE " -o [^ ]*libgvhf_rys\.so " CMakeFiles/gvhf_rys.dir/link.txt)   # output path baked in at build time
cmd=$(sed "s#$orig# -o $out #" CMakeFiles/gvhf_rys.dir/link.txt)
t0=$SECONDS; eval "$cmd $*" > $K/relink-$name.log 2>&1; rc=$?
echo "relink $name rc=$rc in $((SECONDS-t0))s"
