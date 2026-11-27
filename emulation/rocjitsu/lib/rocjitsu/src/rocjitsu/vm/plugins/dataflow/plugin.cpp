// SPDX-License-Identifier: MIT

// Dynamic dataflow-provenance plugin for diagnosing register/spill clobbers.
//
// For every register read in matching dispatches, records the edge
//   (PC of the instruction that produced the value) -> (PC of the reader), register
// following values through VGPR spills (buffer_store/buffer_load to scratch)
// and SGPR spills into VGPR lanes (v_writelane/v_readlane). Edges are written
// per dispatch so passing and failing dispatches of the same kernel can be
// diffed offline. PCs are byte offsets from the kernel entry.

#include "rocjitsu/vm/plugins/dataflow/plugin.h"

#include "rocjitsu/isa/instruction.h"
#include "rocjitsu/vm/amdgpu/compute_unit.h"
#include "rocjitsu/vm/amdgpu/mem_state.h"
#include "rocjitsu/vm/amdgpu/wavefront.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <format>
#include <fstream>

namespace rocjitsu::plugins::dataflow {

namespace {
std::string json_string(const char *json, const char *key) {
  std::string s = json ? json : "";
  std::string k = std::string("\"") + key + "\"";
  auto p = s.find(k);
  if (p == std::string::npos) return {};
  p = s.find(':', p);
  p = s.find('"', p);
  auto e = s.find('"', p + 1);
  if (p == std::string::npos || e == std::string::npos) return {};
  return s.substr(p + 1, e - p - 1);
}

constexpr uint32_t kInitial = 0xFFFFFFFFu;  // value present at wave launch
constexpr uint32_t kSgprBase = 1024;         // register codes: v0..v511, s0.. at 1024+

inline uint64_t edge_key(uint32_t writer, uint32_t reader, uint32_t reg) {
  return (uint64_t(writer & 0xFFFFFF) << 40) | (uint64_t(reader & 0xFFFFFF) << 16) | (reg & 0xFFFF);
}
} // namespace

DataflowPlugin::DataflowPlugin(const char *config_json) : ExecutionPlugin("dataflow") {
  kernel_filter_ = json_string(config_json, "kernel_filter");
  outdir_ = json_string(config_json, "outdir");
  if (outdir_.empty()) outdir_ = ".";
  const auto tp = json_string(config_json, "trace_pc");
  if (!tp.empty()) trace_pc_ = uint32_t(std::stoul(tp, nullptr, 16));
  const auto mn = json_string(config_json, "memtrace_dispatch_nth");
  if (!mn.empty()) memtrace_nth_ = uint32_t(std::stoul(mn));
  const auto tn = json_string(config_json, "trace_dispatch_nth");
  if (!tn.empty()) trace_dispatch_nth_ = uint32_t(std::stoul(tn));
}

void DataflowPlugin::onAmdgpuDispatchPacketProcessed(const KernelDispatchInfo &info) {
  std::lock_guard lock(mutex_);
  const std::string name = info.kernelSymbolOrUnknown() + " " + info.kernelNameOrUnknown();
  if (kernel_filter_.empty() || name.find(kernel_filter_) != std::string::npos) {
    auto &rec = targets_[info.dispatch_id];
    rec = DispatchRecord{};
    rec.entry_pc = info.entry_pc;
    rec.name = name;
    ++ndispatch_;
    if (ndispatch_ == trace_dispatch_nth_) trace_dispatch_id_ = info.dispatch_id;
    if (ndispatch_ == memtrace_nth_) memtrace_dispatch_id_ = info.dispatch_id;
    sink().write(std::format("[dataflow] tracing dispatch {} entry_pc={:#x} {}\n",
                             info.dispatch_id, info.entry_pc, info.kernelNameOrUnknown()));
  }
}

void DataflowPlugin::onAmdgpuWavefrontDispatched(amdgpu::Wavefront &wf) {
  uint64_t entry = 0;
  {
    std::lock_guard lock(mutex_);
    auto it = targets_.find(wf.dispatch_id());
    if (it == targets_.end()) return;
    entry = it->second.entry_pc;
  }
  auto st = std::make_unique<WaveState>();
  st->entry_pc = entry;
  st->vgpr_base = wf.vgpr_alloc().base;
  st->vprov.assign(size_t(wf.vgpr_alloc().count) * 64, kInitial);
  st->vtaint.assign(size_t(wf.vgpr_alloc().count) * 64, 0);
  st->sprov.fill(kInitial);
  {
    std::lock_guard lock(mutex_);
    st->trace = wf.dispatch_id() == trace_dispatch_id_ && !traced_;
    st->memtrace = wf.dispatch_id() == memtrace_dispatch_id_;
  }
  wf.set_plugin_state(slot_index(), std::move(st));
}

bool DataflowPlugin::observes_hot_hooks_for_wavefront(const amdgpu::Wavefront *wf) const {
  return wf && wf->has_plugin_state(slot_index());
}

DataflowPlugin::WaveState *DataflowPlugin::state(const amdgpu::Wavefront *wf) const {
  if (!wf || !wf->has_plugin_state(slot_index())) return nullptr;
  return static_cast<WaveState *>(const_cast<amdgpu::Wavefront *>(wf)->plugin_state(slot_index()));
}

void DataflowPlugin::onAmdgpuBeforeExecuteInstruction(uint64_t pc, const Instruction &inst,
                                                      amdgpu::Wavefront &wf) {
  auto *st = state(&wf);
  if (!st) return;
  st->cur = uint32_t(pc - st->entry_pc);
  if (st->trace) {
    const uint64_t ex = wf.exec();
    if (st->cur != st->last_pc + 4 && st->cur != st->last_pc + 8 && st->cur != st->last_pc + 12)
      st->path.emplace_back(st->cur, ex);           // jump target
    else if (ex != st->last_exec)
      st->path.emplace_back(st->cur | 0x80000000u, ex);  // exec changed (marked)
    st->last_pc = st->cur;
    st->last_exec = ex;
  }
  const auto m = inst.mnemonic();
  st->is_writelane = m.starts_with("v_writelane");
  st->is_readlane = m.starts_with("v_readlane") || m.starts_with("v_readfirstlane");
  st->is_scratch = m.starts_with("buffer_") || m.starts_with("scratch_");
  st->is_vmem = st->is_scratch || m.starts_with("global_") || m.starts_with("flat_") ||
                m.starts_with("ds_");
  st->nvreads = 0;
  st->nsreads = 0;
  st->tmask = 0;
  st->torigin = 0;
}

void DataflowPlugin::add_edge(WaveState &st, uint32_t writer, uint32_t reg) {
  ++st.edges[edge_key(writer, st.cur, reg)];
}

void DataflowPlugin::onAmdgpuReadVgprLanes(const amdgpu::Wavefront *wf, uint32_t physical_reg,
                                           uint64_t lane_mask, uint8_t) {
  auto *st = state(wf);
  if (!st) return;
  const uint32_t reg = physical_reg - st->vgpr_base;
  if (size_t(reg) * 64 >= st->vprov.size()) return;
  {  // one architectural read may arrive as several callbacks: merge by register
    uint32_t i = 0;
    while (i < st->nvreads && st->vreads[i].reg != reg) ++i;
    if (i < st->nvreads) st->vreads[i].lanes |= lane_mask;
    else if (st->nvreads < st->vreads.size()) st->vreads[st->nvreads++] = {reg, lane_mask};
  }
  for (uint64_t m = lane_mask; m; m &= m - 1) {
    const int lane = std::countr_zero(m);
    if (const uint32_t t = st->vtaint[size_t(reg) * 64 + lane]) {
      st->tmask |= uint64_t{1} << lane;
      if (!st->torigin) st->torigin = t;
    }
  }
  // distinct producers across lanes (usually one or two)
  uint32_t seen[8];
  int nseen = 0;
  for (uint64_t m = lane_mask; m; m &= m - 1) {
    const uint32_t w = st->vprov[size_t(reg) * 64 + std::countr_zero(m)];
    bool dup = false;
    for (int i = 0; i < nseen; ++i) dup |= seen[i] == w;
    if (dup) continue;
    if (nseen < 8) seen[nseen++] = w;
    add_edge(*st, w, reg);
  }
}

void DataflowPlugin::onAmdgpuReadScalarRegister(const amdgpu::Wavefront *wf, RegisterRef ref) {
  auto *st = state(wf);
  if (!st || ref.cls != RegClass::SGPR) return;
  for (uint32_t i = 0; i < ref.width; ++i) {
    const uint32_t s = ref.index + i;
    if (s >= st->sprov.size()) continue;
    if (st->nsreads < st->sreads.size()) st->sreads[st->nsreads++] = s;
    add_edge(*st, st->sprov[s], kSgprBase + s);
    if (st->staint[s] && !st->is_writelane) {  // uniform taint reaches every lane
      st->tmask = ~uint64_t{0};
      if (!st->torigin) st->torigin = st->staint[s];
    }
  }
}

void DataflowPlugin::onAmdgpuWriteVgprLanes(const amdgpu::Wavefront *wf, uint32_t physical_reg,
                                            uint64_t lane_mask, uint8_t) {
  auto *st = state(wf);
  if (!st) return;
  const uint32_t reg = physical_reg - st->vgpr_base;
  if (size_t(reg) * 64 >= st->vprov.size()) return;
  uint32_t prov = st->cur;
  uint32_t lane_taint_all = 0;
  if (st->is_writelane && st->nsreads > 0) {  // SGPR spill into a lane
    prov = st->sprov[st->sreads[0]];
    lane_taint_all = st->staint[st->sreads[0]];
  }
  for (uint64_t m = lane_mask; m; m &= m - 1) {
    const int lane = std::countr_zero(m);
    st->vprov[size_t(reg) * 64 + lane] = prov;
    st->vtaint[size_t(reg) * 64 + lane] =
        st->is_writelane ? lane_taint_all : ((st->tmask >> lane) & 1 ? st->torigin : 0);
  }
}

void DataflowPlugin::onAmdgpuWriteScalarRegister(const amdgpu::Wavefront *wf, RegisterRef ref) {
  auto *st = state(wf);
  if (!st || ref.cls != RegClass::SGPR) return;
  uint32_t prov = st->cur;
  uint32_t taint = st->tmask ? st->torigin : 0;
  if (st->is_readlane && st->nvreads > 0 && st->vreads[0].lanes) {  // SGPR reload from a lane
    const auto &r = st->vreads[0];
    const size_t at = size_t(r.reg) * 64 + std::countr_zero(r.lanes);
    prov = st->vprov[at];
    taint = st->vtaint[at];
  }
  for (uint32_t i = 0; i < ref.width; ++i)
    if (ref.index + i < st->sprov.size()) {
      st->sprov[ref.index + i] = prov;
      st->staint[ref.index + i] = taint;
    }
}

void DataflowPlugin::onAmdgpuAfterExecuteInstruction(uint64_t, const Instruction &inst,
                                                     amdgpu::Wavefront &wf) {
  auto *st = state(&wf);
  if (!st) return;
  if (!st->is_vmem || !inst.data()) return;
  const auto *d = static_cast<const amdgpu::VectorMemState *>(inst.data());
  if (!d->exec_mask) return;
  if (d->is_load) {
    const uint32_t dst = d->dst_reg_base - st->vgpr_base;
    const uint32_t n = d->destination_vgpr_count();
    for (uint32_t k = 0; k < n; ++k) {
      if (size_t(dst + k) * 64 >= st->vprov.size()) break;
      for (uint64_t m = d->exec_mask; m; m &= m - 1) {
        const int lane = std::countr_zero(m);
        uint32_t prov = st->cur;
        uint32_t taint = (st->tmask >> lane) & 1 ? st->torigin : 0;  // tainted address
        if (st->is_scratch) {
          auto it = st->mem.find(d->per_lane_addr[lane] + 4ull * k);
          if (it != st->mem.end()) {
            prov = it->second.producer;
            if (!taint) taint = it->second.taint;
            ++st->reloads[edge_key(it->second.store_pc, st->cur, dst + k)];
          } else {
            if (!taint) taint = st->cur + 1;  // never-stored slot: uninitialized value
            ++st->reloads[edge_key(kInitial, st->cur, dst + k)];
            if (st->trace && st->cur == trace_pc_) dump_trace(wf, *st, lane, d->per_lane_addr[lane]);
          }
        }
        st->vprov[size_t(dst + k) * 64 + lane] = prov;
        st->vtaint[size_t(dst + k) * 64 + lane] = taint;
      }
    }
  } else if (!st->is_scratch) {
    if (st->memtrace && st->memseq < 2000000) {
      const auto mnem = inst.mnemonic();
      for (uint64_t m = d->exec_mask; m; m &= m - 1) {
        const int lane = std::countr_zero(m);
        std::vector<uint32_t> vals;
        for (uint32_t j = 0; j < st->nvreads; ++j)
          if ((st->vreads[j].lanes >> lane) & 1) vals.push_back(wf.debug_read_vgpr(st->vreads[j].reg, lane));
        std::sort(vals.begin(), vals.end());
        st->membuf += std::format("{} {:x} {} {} {:x}", st->memseq++, st->cur, mnem, lane,
                                  d->per_lane_addr[lane]);
        for (auto v : vals) st->membuf += std::format(" {:08x}", v);
        st->membuf += '\n';
      }
    }
    const uint64_t lanes = st->tmask & d->exec_mask;
    if (lanes) {
      const char kind = inst.mnemonic().starts_with("ds_") ? 'L' : 'G';
      ++st->taint_sinks[edge_key(st->torigin - 1, st->cur, uint32_t(kind))];
      st->taint_sinks[edge_key(st->torigin - 1, st->cur, uint32_t(kind) | 0x100)] +=
          std::popcount(lanes);
    }
  } else if (st->is_scratch) {
    // store: the data registers are the VGPRs read by this instruction; dword index by register
    uint32_t lo = ~0u;
    for (uint32_t j = 0; j < st->nvreads; ++j) lo = std::min(lo, st->vreads[j].reg);
    for (uint32_t j = 0; j < st->nvreads; ++j) {
      const auto &r = st->vreads[j];
      const uint32_t i = r.reg - lo;
      for (uint64_t m = r.lanes & d->exec_mask; m; m &= m - 1) {
        const int lane = std::countr_zero(m);
        if (st->trace && i == 0 && lane == std::countr_zero(r.lanes & d->exec_mask))
          st->stores_at.emplace_back(st->cur, r.lanes & d->exec_mask);
        st->mem[d->per_lane_addr[lane] + 4ull * i] =
            MemProv{st->vprov[size_t(r.reg) * 64 + lane], st->cur,
                    st->vtaint[size_t(r.reg) * 64 + lane]};
      }
    }
  }
}

void DataflowPlugin::dump_trace(amdgpu::Wavefront &wf, WaveState &st, int lane, uint64_t addr) {
  {
    std::lock_guard lock(mutex_);
    if (traced_) { st.trace = false; return; }
    traced_ = true;
  }
  const std::string path = std::format("{}/trace-d{:05}.txt", outdir_, wf.dispatch_id());
  std::ofstream out(path);
  out << std::format("# wave {} of dispatch {}: uninitialized reload at {:#x}, lane {}, addr {:#x}\n",
                     wf.debug_wave_id(), wf.dispatch_id(), st.cur, lane, addr);
  out << "# P <pc> <exec>  (pc with * = exec change without a jump)\n";
  for (auto [pc, ex] : st.path)
    out << std::format("P {:x}{} {:016x}\n", pc & 0x7FFFFFFFu, (pc >> 31) ? "*" : "", ex);
  out << "# S <scratch store pc> <lanes>\n";
  for (auto [pc, ex] : st.stores_at) out << std::format("S {:x} {:016x}\n", pc, ex);
  st.trace = false;
  sink().write(std::format("[dataflow] wrote path trace -> {}\n", path));
}

void DataflowPlugin::merge_wave(amdgpu::Wavefront &wf) {
  auto *st = state(&wf);
  if (!st) return;
  if (st->memtrace && !st->membuf.empty()) {
    std::ofstream(std::format("{}/memtrace-d{:05}-w{:05}.txt", outdir_, wf.dispatch_id(),
                              wf.debug_wave_id()))
        << st->membuf;
    st->membuf.clear();
  }
  std::lock_guard lock(mutex_);
  auto it = targets_.find(wf.dispatch_id());
  if (it != targets_.end()) {
    for (auto &[k, c] : st->edges) it->second.edges[k] += c;
    for (auto &[k, c] : st->reloads) it->second.reloads[k] += c;
    for (auto &[k, c] : st->taint_sinks) it->second.taint_sinks[k] += c;
    ++it->second.waves;
  }
  st->edges.clear();
  st->reloads.clear();
  st->taint_sinks.clear();
}

void DataflowPlugin::onAmdgpuWavefrontHalted(amdgpu::Wavefront &wf) { merge_wave(wf); }
void DataflowPlugin::onAmdgpuWavefrontCancelled(amdgpu::Wavefront &wf) { merge_wave(wf); }

void DataflowPlugin::onAmdgpuDispatchExecutionEnd(uint32_t dispatch_id) {
  std::lock_guard lock(mutex_);
  auto it = targets_.find(dispatch_id);
  if (it == targets_.end()) return;
  const auto &rec = it->second;
  const std::string path = std::format("{}/dataflow-d{:05}.txt", outdir_, dispatch_id);
  std::ofstream out(path);
  out << std::format("# dispatch {} waves {} entry_pc {:#x} {}\n", dispatch_id, rec.waves,
                     rec.entry_pc, rec.name);
  out << "# E <producer_off> <consumer_off> <reg> <count>   (reg: vN, or sN as 1024+N; "
         "producer ffffff = wave-initial)\n";
  out << "# R <store_off> <reload_off> <dst vreg> <lane-count>\n";
  auto emit = [&](char tag, const auto &map) {
    for (auto &[k, c] : map)
      out << std::format("{} {:x} {:x} {} {}\n", tag, uint32_t(k >> 40) & 0xFFFFFF,
                         uint32_t(k >> 16) & 0xFFFFFF, uint32_t(k & 0xFFFF), c);
  };
  out << "# T <taint origin off> <sink off> <kind: 71=G global, 76=L lds; +256 = lane count> <n>\n";
  emit('E', rec.edges);
  emit('R', rec.reloads);
  emit('T', rec.taint_sinks);
  sink().write(std::format("[dataflow] dispatch {}: {} waves, {} edges, {} reload pairs, {} taint sinks -> {}\n",
                           dispatch_id, rec.waves, rec.edges.size(), rec.reloads.size(),
                           rec.taint_sinks.size(), path));
  targets_.erase(it);
}

} // namespace rocjitsu::plugins::dataflow
