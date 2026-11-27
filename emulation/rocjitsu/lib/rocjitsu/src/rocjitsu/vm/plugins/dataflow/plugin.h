// SPDX-License-Identifier: MIT

#pragma once

#include "rocjitsu/vm/plugins/execution_plugin.h"
#include "rocjitsu/vm/plugins/kernel_dispatch_info.h"
#include "rocjitsu/vm/plugins/wavefront_state.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rocjitsu::plugins::dataflow {

class DataflowPlugin final : public ExecutionPlugin {
public:
  explicit DataflowPlugin(const char *config_json);

  bool observes_hot_hooks_for_wavefront(const amdgpu::Wavefront *wf) const override;
  bool observes_async_instruction_issued() const override { return false; }
  bool observes_memory_instruction_routing() const override { return false; }

  void onAmdgpuDispatchPacketProcessed(const KernelDispatchInfo &info) override;
  void onAmdgpuDispatchExecutionEnd(uint32_t dispatch_id) override;
  void onAmdgpuWavefrontDispatched(amdgpu::Wavefront &wf) override;
  void onAmdgpuWavefrontHalted(amdgpu::Wavefront &wf) override;
  void onAmdgpuWavefrontCancelled(amdgpu::Wavefront &wf) override;

  void onAmdgpuBeforeExecuteInstruction(uint64_t pc, const Instruction &inst,
                                        amdgpu::Wavefront &wf) override;
  void onAmdgpuAfterExecuteInstruction(uint64_t pc, const Instruction &inst,
                                       amdgpu::Wavefront &wf) override;
  void onAmdgpuReadVgprLanes(const amdgpu::Wavefront *wf, uint32_t physical_reg,
                             uint64_t lane_mask, uint8_t byte_mask) override;
  void onAmdgpuWriteVgprLanes(const amdgpu::Wavefront *wf, uint32_t physical_reg,
                              uint64_t lane_mask, uint8_t byte_mask) override;
  void onAmdgpuReadScalarRegister(const amdgpu::Wavefront *wf, RegisterRef reg) override;
  void onAmdgpuWriteScalarRegister(const amdgpu::Wavefront *wf, RegisterRef reg) override;

private:
  struct VRead {
    uint32_t reg = 0;
    uint64_t lanes = 0;
  };
  struct MemProv {
    uint32_t producer;
    uint32_t store_pc;
    uint32_t taint;  // 0 = clean, else origin offset + 1
  };
  struct WaveState final : WavefrontState {
    uint64_t entry_pc = 0;
    uint32_t vgpr_base = 0;
    uint32_t cur = 0;
    bool is_writelane = false, is_readlane = false, is_scratch = false, is_vmem = false;
    std::vector<uint32_t> vprov;          // [vgpr*64 + lane] -> producer offset
    std::vector<uint32_t> vtaint;         // [vgpr*64 + lane] -> taint origin (+1), 0 = clean
    std::array<uint32_t, 128> staint{};   // sgpr -> taint origin (+1)
    uint64_t tmask = 0;                   // lanes with a tainted source in this instruction
    uint32_t torigin = 0;                 // first taint origin seen in this instruction
    std::array<uint32_t, 128> sprov{};    // sgpr -> producer offset
    std::array<VRead, 16> vreads{};
    uint32_t nvreads = 0;
    std::array<uint32_t, 16> sreads{};
    uint32_t nsreads = 0;
    std::unordered_map<uint64_t, MemProv> mem;  // scratch byte address -> provenance
    std::unordered_map<uint64_t, uint64_t> edges, reloads;
    std::unordered_map<uint64_t, uint64_t> taint_sinks;  // (origin, sink pc, kind) -> lanes
    bool trace = false;                      // record control-flow path for this wave
    uint32_t last_pc = 0xFFFFFFFFu;
    uint64_t last_exec = 0;
    std::vector<std::pair<uint32_t, uint64_t>> path;  // (pc, exec) at control-flow events
    std::vector<std::pair<uint32_t, uint64_t>> stores_at;  // (pc, lanes) of scratch stores
    bool memtrace = false;
    uint64_t memseq = 0;
    std::string membuf;  // memory side-effect log for this wave
  };
  struct DispatchRecord {
    uint64_t entry_pc = 0;
    std::string name;
    std::unordered_map<uint64_t, uint64_t> edges, reloads, taint_sinks;
    uint64_t waves = 0;
  };

  WaveState *state(const amdgpu::Wavefront *wf) const;
  void add_edge(WaveState &st, uint32_t writer, uint32_t reg);
  void merge_wave(amdgpu::Wavefront &wf);
  void dump_trace(amdgpu::Wavefront &wf, WaveState &st, int lane, uint64_t addr);

  std::string kernel_filter_, outdir_;
  uint32_t trace_pc_ = 0xFFFFFFFFu;   // dump the path of the first wave with an uninit reload here
  uint32_t trace_dispatch_nth_ = 0;   // ...in the nth traced dispatch (1-based; 0 = off)
  uint32_t ndispatch_ = 0;
  uint32_t trace_dispatch_id_ = 0xFFFFFFFFu;
  bool traced_ = false;
  uint32_t memtrace_nth_ = 0;
  uint32_t memtrace_dispatch_id_ = 0xFFFFFFFFu;
  std::mutex mutex_;
  std::unordered_map<uint32_t, DispatchRecord> targets_;
};

} // namespace rocjitsu::plugins::dataflow
