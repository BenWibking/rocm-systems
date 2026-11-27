# dataflow plugin

A debugging plugin for diagnosing register and spill miscompiles (for example,
spill code executed under the wrong EXEC mask). It was written to root-cause
[ROCm/llvm-project#5600](https://github.com/ROCm/llvm-project/issues/5600).

For each dispatch whose kernel name contains `kernel_filter`, it tracks per
VGPR lane and per SGPR the PC of the instruction that produced the current
value. It follows values through scratch spills (`buffer_*`/`scratch_*` loads
and stores) and through SGPR spills into VGPR lanes (`v_writelane` /
`v_readlane`). From this it records:

- **E** edges: producer PC → consumer PC for every register read.
- **R** pairs: scratch store PC → reload PC (`ffffff` = the slot was never
  stored by that lane).
- **T** taint sinks: values reloaded from never-written scratch that reach
  an LDS or global store or atomic, keyed by the originating reload PC.

PCs are byte offsets from the kernel entry, so they match an
`llvm-objdump` disassembly of the kernel symbol.

## Configuration

```json
{
  "plugins": {
    "dataflow": {
      "kernel_filter": "rys_ejk_ip1_1011",
      "outdir": "/path/to/output",
      "trace_pc": "7ec8",
      "trace_dispatch_nth": "4",
      "memtrace_dispatch_nth": "4"
    }
  },
  "require_all_plugins": true
}
```

| Key | Meaning |
|---|---|
| `kernel_filter` | Substring matched against the kernel symbol and name (empty = all kernels). |
| `outdir` | Directory for output files. |
| `trace_pc`, `trace_dispatch_nth` | In the nth traced dispatch, dump the control-flow/EXEC path of the first wave that reloads a never-written slot at `trace_pc` (hex offset) → `trace-dNNNNN.txt`. |
| `memtrace_dispatch_nth` | In the nth traced dispatch, log every LDS/global store or atomic per active lane (PC, mnemonic, address, sorted values of all VGPRs read) → `memtrace-dNNNNN-wNNNNN.txt`. Run two builds on a 1-CU topology and diff. |

Per-dispatch results go to `dataflow-dNNNNN.txt`.

## Caveats

- `memtrace` reads register values with `Wavefront::debug_read_vgpr`, which
  this branch exports (`RJ_API_EXPORT`) so the plugin can link against it.
- One architectural VGPR read may arrive as several single-lane callbacks;
  the plugin merges them by register.
- Taint is lane-wise and keeps the first origin seen per instruction, so it
  over-approximates. Uninitialized reloads in inactive lanes after
  reconvergence are normal; only taint reaching a sink is interesting.
- `memtrace` writes one file per `debug_wave_id()`. With the IDs seen so far
  (all 0), waves overwrite each other's files. Key on a per-dispatch wave
  counter if you need every wave.

## Analysis scripts

[`tools/`](tools/) has the scripts used with this plugin for
ROCm/llvm-project#5600: per-launch result comparison, link-time option
bisection, LTO bitcode extraction, rocjitsu configs (including a 1-CU
topology), passing/failing dataflow diffs, and a static MIR interference
checker. See [`tools/README.md`](tools/README.md).
