# Analysis scripts for ROCm/llvm-project#5600

These are the scripts used with the `dataflow` plugin to root-cause
[ROCm/llvm-project#5600](https://github.com/ROCm/llvm-project/issues/5600).
They're specific to that investigation: gpu4pyscf's `rys_ejk_ip1_1011` kernel
in `libgvhf_rys.so`, a "plain" build and a `-mllvm -disable-machine-licm`
("nolicm") build. They're kept here as worked examples to adapt, not as
general tools.

## Layout and environment

All scripts read their locations from the environment:

| Variable | Meaning |
|---|---|
| `WORK` | Workspace containing `v102/` (venv with the ROCm 10.2.0 runtime SDK, CuPy and PySCF) and the scripts' outputs. |
| `KEEP` | Results directory (default `$WORK/keep`). Expects `inst-plain/`, `inst-nolicm/` (gpu4pyscf `pip install --prefix` trees) and `bt-plain/` (the plain build's CMake build tree, for relinking). |
| `RJ_ROOT` | rocjitsu source dir (`emulation/rocjitsu`) with a `build/` tree (for `rj-run.sh`). |
| `RJCONFIG` | Optional rocjitsu config for `rj-run.sh` (default: stock `gfx90a_mi210_kmd.json`). |
| `RJ_SETUP` | Optional command run before rocjitsu, e.g. to load the GCC runtime it was built with. |

## Scripts

| Script | Purpose |
|---|---|
| `per_quartet.py <basis>` | Wraps `RYS_per_atom_jk_ip1`. Each launch gets its own zeroed output buffer, and the script prints one JSON record per shell-quartet launch (angular momenta, primitive counts, contribution), so two builds can be compared launch by launch. |
| `only1011.py <basis>` | Same, but launches only the `(ps\|pp)` quartets, to keep simulation short. |
| `run.sh <variant> <script> [args]` | Runs a script against `$KEEP/inst-<variant>` on the ROCm 10.2.0 runtime. |
| `check1011.py <variant>` | Compares `(ps\|pp)` contributions of a variant against the nolicm reference. |
| `relink.sh <name> [link flags]` | Relinks `libgvhf_rys.so` (device codegen happens at link time with `-fgpu-rdc`) with extra flags, e.g. `-mllvm -disable-postra-machine-licm`, into `$KEEP/inst-<name>`. |
| `try.sh <name> [link flags]` | `relink.sh`, then run and check, for one option variant. |
| `st.sh` | Relinks with `-save-temps` to capture the device LTO bitcode (`*.precodegen.bc`). |
| `rj-run.sh <variant> <basis>` | Runs `only1011.py` under rocjitsu gfx90a simulation. |
| `make_configs.py <rj-src> <outdir-prefix> [--one-cu] [key=value ...]` | Writes rocjitsu configs with the dataflow plugin enabled, optionally on a 1-CU topology. |
| `dfdiff.py` | Diffs dataflow-plugin edges and reload pairs between failing and passing dispatches of the same binary. |
| `racheck.py regs\|slots\|sgprlanes A.txt B.txt` | Static interference check on `-print-after-all` MIR snapshots. It computes liveness on the earlier snapshot, recovers the register or slot assignment from the later one by aligning slot indexes, and reports overlapping live values. Validate it with an injected clobber before trusting a clean result. The `sgprlanes` mode's alignment is unreliable (see the playbook in the issue comment). |

## Example: dataflow run on one CU

```sh
export WORK=/path/to/workspace RJ_ROOT=/path/to/rocm-systems/emulation/rocjitsu
python3 make_configs.py $RJ_ROOT $WORK/keep/mt --one-cu memtrace_dispatch_nth=4
RJCONFIG=$PWD/gfx90a_dataflow_1cu_plain.json  ./rj-run.sh plain  6-31g > $WORK/keep/rjmt-plain.out  2>&1
RJCONFIG=$PWD/gfx90a_dataflow_1cu_nolicm.json ./rj-run.sh nolicm 6-31g > $WORK/keep/rjmt-nolicm.out 2>&1
```
