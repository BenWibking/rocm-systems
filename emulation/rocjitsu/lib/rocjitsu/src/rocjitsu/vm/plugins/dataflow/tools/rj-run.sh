#!/bin/bash
# usage: rj-run.sh <variant> <basis>   -- run only the (ps|pp) quartets under rocjitsu gfx90a simulation
: "${WORK:?set WORK to the investigation workspace (venvs v102/, keep/, scripts)}"; KEEP=${KEEP:-$WORK/keep}; W=$WORK; K=$KEEP; v=$1; b=$2
: "${RJ_ROOT:?set RJ_ROOT to the rocjitsu source dir (emulation/rocjitsu) with a build/ tree}"; T=$(cd "$(dirname "$0")" && pwd)
RJ=$RJ_ROOT; R102=$($W/v102/bin/rocm-sdk path --root)
export HOME=/tmp/h-$v CUPY_CACHE_DIR=/tmp/cupy-$v XDG_CACHE_HOME=/tmp/c-$v ROCJITSU_RUNTIME_DIR=/tmp/rj-$v; mkdir -p $HOME $ROCJITSU_RUNTIME_DIR /tmp/run-$v; cd /tmp/run-$v
${RJ_SETUP:-true}   # e.g. RJ_SETUP='module load gcc-native/14' for the GCC runtime rocjitsu was built with
RJBIN=$(find $RJ/build -maxdepth 3 -name rocjitsu -type f -perm -u+x | head -1)
time env PATH=$W/v102/bin:$R102/bin:$PATH ROCM_PATH=$R102 HIP_PATH=$R102 LD_LIBRARY_PATH=$R102/lib:$RJ/build \
  PYTHONPATH=$K/inst-$v/lib/python3.11/site-packages \
  $RJBIN --config ${RJCONFIG:-$RJ/configs/gfx90a_mi210_kmd.json} -- $W/v102/bin/python -W ignore $T/only1011.py $b
