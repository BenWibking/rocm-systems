#!/bin/bash
# usage: run.sh <variant> <script> [args...]  -- runs on the held GPU allocation
: "${WORK:?set WORK to the investigation workspace (venvs v102/, keep/, scripts)}"; KEEP=${KEEP:-$WORK/keep}; W=$WORK; K=$KEEP; v=$1; shift
R102=$($W/v102/bin/rocm-sdk path --root)
export HOME=/tmp/h CUPY_CACHE_DIR=/tmp/cupy XDG_CACHE_HOME=/tmp/c; mkdir -p /tmp/h /tmp/run; cd /tmp/run
exec env PATH=$W/v102/bin:$R102/bin:$PATH ROCM_PATH=$R102 HIP_PATH=$R102 LD_LIBRARY_PATH=$R102/lib \
  PYTHONPATH=$K/inst-$v/lib/python3.11/site-packages $W/v102/bin/python -W ignore "$@"
