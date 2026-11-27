#!/bin/bash
# usage: st.sh  -- relink libgvhf_rys.so with -save-temps into $KEEP/st (device LTO bitcode, .s, etc.)
: "${WORK:?set WORK to the investigation workspace (venvs v102/, keep/, scripts)}"; KEEP=${KEEP:-$WORK/keep}; K=$KEEP; mkdir -p $K/st; cd $K/bt-plain/gvhf-rys
orig=$(grep -oE " -o [^ ]*libgvhf_rys\.so " CMakeFiles/gvhf_rys.dir/link.txt)
cmd=$(sed "s#$orig# -o $K/st/libgvhf_rys.so #" CMakeFiles/gvhf_rys.dir/link.txt)
cd $K/st && cmd=$(echo "$cmd" | sed "s#CMakeFiles/#$K/bt-plain/gvhf-rys/CMakeFiles/#g")
t0=$SECONDS; eval "$cmd -save-temps" > st.log 2>&1; echo "st rc=$? $((SECONDS-t0))s"; ls -la $K/st | head -30
