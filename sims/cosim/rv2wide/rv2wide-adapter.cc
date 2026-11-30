// Reconstructs two/three-slot Superscalar admissions, deferred services, and precise split/trap outcomes.
// SPDX-License-Identifier: Apache-2.0
#include "adapter.h"
#include "../events/atomic.h"
#include <bit>
#include <algorithm>
#include <stdexcept>

namespace rhodium::cosim::rv2wide {
void HartAdapter::require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(std::string("RV2Wide cosim: ") + message);
}
void HartAdapter::gpr(Collector& c, Word instance, Id id, bool write, Word rd, Word data) {
  const bool actual = write && rd;
  const Word mask = c.reset_state(instance).xlen == 32 ? UINT32_MAX : UINT64_MAX;
  if (actual) c.effect(instance,id,{0,0},RegisterWrite{Bank::Integer,rd,0,mask,data & mask});
  c.seal(instance,id,0,actual);
}
void HartAdapter::memory(Collector& c, Word instance, const Owner& owner, Word value, bool fault) {
  const auto& l = owner.lane;
  require(l.access >= 1 && l.access <= 6 && l.width <= 3, "invalid memory operation");
  // A completed block zero reports eight physical store beats. Preserve the
  // original operand for a rejected attempt; it is also the architectural TVAL.
  if (l.access == 6) {
    const Word count = fault ? 1 : 8;
    for (Word i = 0; i < count; ++i) {
      c.effect(instance,owner.id,{1,i},MemoryEffect{0,i*8,AccessKind::Store,
        fault ? l.address : (l.address & ~Word{63})+i*8,
        owner.physical && !fault,(owner.address & ~Word{63})+i*8,255,
        false,!fault,0,0,fault ? AccessResult::Fault : AccessResult::Success});
    }
    c.seal(instance,owner.id,1,count);
    return;
  }
  const bool reads = l.access == 1 || l.access == 3 || l.access == 5;
  const bool writes = l.access == 2 || l.access == 4 || l.access == 5;
  const bool failed_sc = l.access == 4 && value;
  const auto kind = l.access == 1 ? AccessKind::Load : l.access == 2 ? AccessKind::Store :
                    l.access == 3 ? AccessKind::Lr : l.access == 4 ? AccessKind::Sc : AccessKind::Amo;
  const Word data = l.access == 5 && !fault ? atomic_written_value(l.atomic,value,l.store_data,l.width == 2 ? 32 : 64) : l.store_data;
  c.effect(instance,owner.id,{1,0},MemoryEffect{0,0,kind,l.address,owner.physical && !fault,owner.address,
    (Word{1} << (Word{1} << l.width))-1,reads && !fault,writes && !fault && !failed_sc,value,data,
    fault ? AccessResult::Fault : failed_sc ? AccessResult::ScFailure : AccessResult::Success});
  c.seal(instance,owner.id,1,1);
}
void HartAdapter::split_memory(Collector& c, Word instance, const Hart& h, bool fault, Word fault_address) {
  require(h.split.has_value(), "split outcome has no WB owner");
  const auto& owner = *h.split;
  const bool store = owner.lane.access == 2;
  const Word address_mask = c.reset_state(instance).xlen == 32 ? UINT32_MAX : UINT64_MAX;
  Word index = 0;
  for (const auto& fragment : h.fragments) {
    require(fragment.response.has_value() && fragment.mask, "split prefix did not complete");
    const unsigned offset = std::countr_zero(fragment.mask);
    c.effect(instance,owner.id,{1,index++},MemoryEffect{
      0,(fragment.virtual_address-owner.lane.address) & address_mask,store ? AccessKind::Store : AccessKind::Load,
      fragment.virtual_address,true,fragment.address+offset,fragment.mask >> offset,!store,store,
      *fragment.response >> (8*offset),fragment.data >> (8*offset),AccessResult::Success});
  }
  if (fault) {
    const Word offset = (fault_address-owner.lane.address) & address_mask, bytes = Word{1} << owner.lane.width;
    require(offset < bytes, "split fault outside the architectural access");
    c.effect(instance,owner.id,{1,index++},MemoryEffect{
      0,offset,store ? AccessKind::Store : AccessKind::Load,fault_address,false,0,
      (Word{1} << (bytes-offset))-1,false,false,0,0,AccessResult::Fault});
  }
  c.seal(instance,owner.id,1,index);
}
void HartAdapter::flush(Collector& c) {
  for (const auto& [instance, frame] : frames_) {
    require(c.sample() == *frame.sample && c.epoch(instance) == frame.epoch, "stale sample or epoch");
    auto found = harts_.find(instance);
    if (found == harts_.end() || found->second.epoch != frame.epoch) {
      Hart initial{}; initial.epoch = frame.epoch;
      found = harts_.insert_or_assign(instance,std::move(initial)).first;
    }
    resolve(c,instance,found->second,frame);
  }
  frames_.clear();
}
void HartAdapter::resolve(Collector& c, Word instance, Hart& h, const Frame& f) {
  const auto& boundary = std::get<std::optional<BoundarySample>>(f.events);
  const auto& physical = std::get<std::optional<PhysicalSample>>(f.events);
  require(boundary && physical, "incomplete sample");
  for (const auto& lane : f.lanes) require(lane.has_value(), "missing WB lane");
  for (const auto& value : f.completions) require(value.has_value(), "missing completion lane");
  const auto& b = *boundary; const auto& p = *physical;
  h.hpm_overflows |= h.hpm_previous_overflow;
  Environment environment{b.interrupts,b.time,h.cycle,bool(b.interrupt_boundary)};
  // Only the interrupt record uses the recognition edge's external inputs.
  // Instructions retiring between RR and WB still sample their own environment.
  if (b.interrupt) {
    require(h.interrupt_inputs.has_value() && !b.interrupt_accept, "interrupt without an older RR marker");
    environment.interrupt_inputs = h.interrupt_inputs->pins;
    environment.time = h.interrupt_inputs->time;
    h.interrupt_inputs.reset();
  }
  if (b.interrupt_kill) h.interrupt_inputs.reset();
  if (b.interrupt_accept) {
    require(!h.interrupt_inputs && !b.interrupt_kill, "overlapping interrupt markers");
    h.interrupt_inputs = Hart::InterruptInputs{b.interrupts,b.time};
  }
  if (b.hpm_enabled) environment.hpm_counters.emplace(3,b.hpm_counter);
  environment.hpm_overflows = h.hpm_overflows;
  c.sampled_environment(instance,std::move(environment));
  if (b.trap || b.interrupt || std::any_of(f.lanes.begin(), f.lanes.begin()+3, [](const auto& lane) { return lane->retired || lane->split; })) h.hpm_overflows = 0;
  h.hpm_previous_overflow = b.hpm_overflow ? Word{8} : 0;

  // Old returns resolve before new admissions, permitting same-edge destination reuse.
  const auto& wb = *f.completions[3];
  const auto& multiply = *f.completions[1];
  const auto fp = f.fp[0].value_or(FpSample{});
  const bool variable_due = !h.returns.empty() && h.returns.front().due == h.cycle;
  const bool fp_gpr_return = fp.valid && fp.destination == 1 && fp.rd;
  if (variable_due) {
    require(wb.valid && !multiply.valid, "variable WB completion lost its reserved write cycle");
    const auto returned = h.returns.front(); h.returns.pop_front();
    require((returned.owner.lane.memory || wb.pc == returned.value.pc) && wb.rd == returned.value.rd && wb.write == returned.value.write && wb.data == returned.value.data,
            "WB completion changed in the feed-forward pipeline");
    gpr(c,instance,returned.owner.id,wb.write,wb.rd,wb.data);
  } else if (wb.valid) {
    const bool matches_fp = fp_gpr_return && wb.pc == fp.pc && wb.rd == fp.rd && wb.write && wb.data == fp.value;
    const bool matches_multiply = multiply.valid && wb.pc == multiply.pc && wb.rd == multiply.rd && wb.write == multiply.write && wb.data == multiply.data;
    require(matches_fp != matches_multiply, "fixed WB completion has no unique direct source");
  }
  require(h.returns.empty() || h.returns.front().due > h.cycle, "missing scheduled WB completion");
  auto take_load = [&](bool floating, Word rd) {
    const auto it = std::find_if(h.loads.begin(),h.loads.end(),[&](const Owner& owner) {
      return (owner.lane.fp == 2) == floating && owner.lane.rd == rd;
    });
    require(it != h.loads.end(), "unowned memory destination");
    auto owner = *it;
    h.loads.erase(it);
    return owner;
  };
  if (p.store_ack) {
    require(!h.stores.empty(), "unowned scalar store ACK");
    const auto owner = h.stores.front(); h.stores.pop_front();
    memory(c,instance,owner,0,false);
    gpr(c,instance,owner.id,false,0,0);
  }
  unsigned selected = 0;
  for (unsigned service = 0; service < 3; ++service) {
    const auto& value = *f.completions[service];
    if (!value.valid) continue;
    if (service != 1) require(++selected == 1, "variable completion arbiter has no unique source");
    Owner owner;
    if (service == 0) {
      owner = take_load(false,value.rd);
      require(owner.lane.fp != 2, "FP load returned on integer port");
    } else {
      auto& queue = h.arithmetic[service-1];
      require(!queue.empty(), "service completion has no owner");
      owner = queue.front(); queue.pop_front();
    }
    require((service == 0 || value.pc == owner.lane.pc) && value.rd == owner.lane.rd && value.write == owner.lane.write, "deferred owner mismatch");
    if (service == 0) memory(c,instance,owner,value.data,false);
    if (service == 1) {
      require(owner.due == h.cycle && wb.valid, "multiply missed its fixed RF write cycle");
      gpr(c,instance,owner.id,value.write,value.rd,value.data);
    } else h.returns.push_back({owner,value,h.cycle+3});
  }
  require(h.arithmetic[0].empty() || h.arithmetic[0].front().due > h.cycle, "missing scheduled multiply completion");

  if (p.fragment_valid) {
    require(h.split && h.fragments.size() < 2 && (h.fragments.empty() || h.fragments.back().response), "unowned or overlapping split fragment");
    h.fragments.push_back({p.fragment_address,p.fragment_virtual,p.fragment_mask,p.fragment_data,{}});
  }
  if (p.fragment_response) {
    require(!h.fragments.empty() && !h.fragments.back().response, "unowned split response");
    h.fragments.back().response = p.fragment_response_data;
  }

  auto allocate = [&](const LaneSample& lane) {
    require(h.next != UINT64_MAX, "instruction order wrapped");
    const Id id{h.epoch,h.next++};
    const Word bytes = lane.fetch_fault ? 0 : (lane.encoding & 3) == 3 ? 4 : 2;
    c.instruction(instance,id,{lane.pc,lane.encoding,bytes,bytes,{b.privilege,bool(b.virtualized)},Word(3 + (lane.vector ? 32 : 0))});
    if (lane.vector) {
      vector.capture(*f.sample,instance,h.epoch,vector::Allocate{id.order,1,Word(vector.admitted(instance)),lane.encoding});
      // The shared vector producer owns VRF, scalar-result and memory effects.
      gpr(c,instance,id,false,0,0);
      c.seal(instance,id,1,0);
    }
    return Owner{id,lane,false,0};
  };
  std::optional<Owner> inline_fp_load;
  for (unsigned slot = 0; slot < 3; ++slot) {
    const auto& lane = *f.lanes[slot];
    require(!(lane.split && lane.retired), "split owner retired at capture");
    if (!lane.retired && !lane.split) continue;
    if (lane.split) {
      require(!h.split, "overlapping split WB owners"); h.split = allocate(lane); h.fragments.clear();
      continue;
    }
    const bool split = h.split.has_value();
    require(!split || (slot == 0 && h.split->lane.pc == lane.pc), "retirement bypassed a split owner");
    auto owner = split ? *h.split : allocate(lane);
    c.retire(instance,owner.id,{lane.next_pc,{b.next_privilege,bool(b.next_virtualized)}});
    if (owner.lane.vector) {
      if (split) { h.split.reset(); h.fragments.clear(); }
    } else if (lane.fp == 1) {
      require(!split, "arithmetic retained as split access");
      c.seal(instance,owner.id,1,0);
      h.fp.push_back({owner,h.cycle+lane.fp_delay,lane.fp_delay==UINT64_MAX});
    } else if (lane.deferred) {
      require(!split && lane.service < 3, "invalid deferred admission");
      owner.physical = lane.service == 0 && p.request_valid;
      owner.address = p.request_address;
      if (lane.memory) require(owner.physical, "accepted memory has no physical address");
      else c.seal(instance,owner.id,1,0);
      if (lane.service == 1) owner.due = h.cycle + 1;
      if (lane.service == 0) {
        const bool ack = lane.access == 2 || lane.access == 6;
        (ack ? h.stores : h.loads).push_back(owner);
      } else h.arithmetic[lane.service-1].push_back(owner);
    } else {
      if (lane.fp == 2) inline_fp_load = owner;
      else gpr(c,instance,owner.id,lane.write,lane.rd,lane.data);
      if (split) { split_memory(c,instance,h,false,0); h.split.reset(); h.fragments.clear(); }
      else if (lane.memory) {
        owner.physical = h.hit_valid; owner.address = h.hit_address;
        require(owner.physical, "cache hit has no translated address");
        memory(c,instance,owner,lane.data,false);
      } else c.seal(instance,owner.id,1,0);
    }
  }
  // Fixed owners are selected by their booked return cycle, not PC matching or callback order.
  // Deferred loads are matched by register bank and destination.
  for (unsigned index=0; index<2; ++index) {
    const auto value = f.fp[index].value_or(FpSample{});
    if (!value.valid) continue;
    Owner owner{};
    const bool delayed_load = index == 1 && !inline_fp_load;
    if (index == 0) {
      auto found=std::find_if(h.fp.begin(),h.fp.end(),[&](const FpOwner& candidate) {
        return candidate.variable ? candidate.owner.lane.rd==value.rd && candidate.owner.lane.fp_destination==value.destination :
                                    candidate.due==h.cycle;
      });
      require(found!=h.fp.end(),"FP return has no authorized owner");
      owner=found->owner; h.fp.erase(found);
    } else if (inline_fp_load) {
      owner=*inline_fp_load; inline_fp_load.reset();
    } else {
      owner=take_load(true,value.rd);
      require(owner.lane.fp==2,"FP load has no FP memory owner");
      memory(c,instance,owner,value.value,false);
    }
    require((delayed_load || owner.lane.pc==value.pc) && owner.lane.rd==value.rd && owner.lane.fp_destination==value.destination,"FP completion owner mismatch");
    Word effects=0;
    if (value.destination==2 || (value.destination==1 && value.rd)) {
      require(value.flen==32 || value.flen==64, "invalid FP register width");
      const Word width = value.destination==2 ? value.flen : c.reset_state(instance).xlen;
      const Word mask = width==64 ? UINT64_MAX : UINT32_MAX;
      c.effect(instance,owner.id,{0,effects++},RegisterWrite{value.destination==2 ? Bank::FloatingPoint : Bank::Integer,value.rd,0,mask,value.value & mask});
    }
    if (value.flags_valid)
      c.effect(instance,owner.id,{0,effects++},CsrUpdate{1,CsrOperation::SetBits,31,value.flags});
    c.seal(instance,owner.id,0,effects);
  }
  require(!inline_fp_load,"FP hit omitted its architectural write");
  for (const auto& owner:h.fp) require(owner.variable || owner.due>h.cycle,"missing fixed FP completion");
  const Word cause_mask = (Word{1} << (c.reset_state(instance).xlen-1))-1;
  const Trap trap{b.cause & cause_mask,b.epc,b.tval,b.target,{b.target_privilege,bool(b.target_virtualized)},bool(b.guest_valid),b.htval,b.htinst};
  require(!(b.interrupt && b.trap), "interrupt and synchronous trap coincide");
  if (b.trap) {
    const auto& fault = *f.lanes[3];
    require(!h.split || h.split->lane.pc == fault.pc, "trap bypassed a split owner");
    const auto owner = h.split ? *h.split : allocate(fault);
    c.exception(instance,owner.id,trap);
    if (owner.lane.vector) { h.split.reset(); h.fragments.clear(); }
    else {
      gpr(c,instance,owner.id,false,0,0);
      if (h.split) { split_memory(c,instance,h,true,b.tval); h.split.reset(); h.fragments.clear(); }
      else if (fault.memory) memory(c,instance,owner,0,true);
      else c.seal(instance,owner.id,1,0);
    }
  }
  if (b.interrupt) {
    require(!h.split, "interrupt bypassed a split owner");
    require(h.next != UINT64_MAX, "instruction order wrapped");
    c.interrupt(instance,{h.epoch,h.next++},{trap,0});
  }
  h.hit_valid = p.pipeline_valid; h.hit_address = p.pipeline_address;
  ++h.cycle;
}
}

using namespace rhodium::cosim::observation;
using rhodium::cosim::rv2wide::HartAdapter;
using rhodium::cosim::rv2wide::LaneSample;
using rhodium::cosim::rv2wide::BoundarySample;
using rhodium::cosim::rv2wide::CompletionSample;
using rhodium::cosim::rv2wide::PhysicalSample;
extern "C" void rhodium_rv2wide_fp(std::int64_t instance, std::int64_t index, std::int64_t valid, std::int64_t pc, std::int64_t rd, std::int64_t destination, std::int64_t value, std::int64_t flags_valid, std::int64_t flags, std::int64_t flen) noexcept {
  dpi_receive_adapter<HartAdapter>([&](HartAdapter& adapter, Collector& c) {
    adapter.capture(c.sample(),Word(instance),c.epoch(Word(instance)),rhodium::cosim::rv2wide::FpSample{Word(index),Word(valid),Word(pc),Word(rd),Word(destination),Word(value),Word(flags_valid),Word(flags),Word(flen)});
  });
}
extern "C" void rhodium_rv2wide_lane(std::int64_t instance, std::int64_t index, std::int64_t retired, std::int64_t split, std::int64_t pc, std::int64_t encoding, std::int64_t next_pc, std::int64_t fetch_fault, std::int64_t rd, std::int64_t write, std::int64_t data, std::int64_t deferred, std::int64_t service, std::int64_t memory, std::int64_t address, std::int64_t access, std::int64_t width, std::int64_t atomic, std::int64_t store_data, std::int64_t fp, std::int64_t fp_destination, std::int64_t fp_delay, std::int64_t vector) noexcept {
  dpi_receive_adapter<HartAdapter>([&](HartAdapter& adapter, Collector& c) {
    adapter.capture(c.sample(),Word(instance),c.epoch(Word(instance)),LaneSample{Word(index),Word(retired),Word(split),Word(pc),Word(encoding),Word(next_pc),Word(fetch_fault),Word(rd),Word(write),Word(data),Word(deferred),Word(service),Word(memory),Word(address),Word(access),Word(width),Word(atomic),Word(store_data),Word(fp),Word(fp_destination),Word(fp_delay),Word(vector)});
  });
}
extern "C" void rhodium_rv2wide_boundary(std::int64_t instance, std::int64_t privilege, std::int64_t next_privilege, std::int64_t interrupt, std::int64_t trap, std::int64_t cause, std::int64_t epc, std::int64_t tval, std::int64_t target, std::int64_t target_privilege, std::int64_t interrupts, std::int64_t time, std::int64_t interrupt_boundary, std::int64_t virtualized, std::int64_t next_virtualized, std::int64_t target_virtualized, std::int64_t guest_valid, std::int64_t htval, std::int64_t htinst, std::int64_t hpm_enabled, std::int64_t hpm_counter, std::int64_t hpm_overflow, std::int64_t interrupt_accept, std::int64_t interrupt_kill) noexcept {
  dpi_receive_adapter<HartAdapter>([&](HartAdapter& adapter, Collector& c) {
    adapter.capture(c.sample(),Word(instance),c.epoch(Word(instance)),BoundarySample{Word(privilege),Word(next_privilege),Word(interrupt),Word(trap),Word(cause),Word(epc),Word(tval),Word(target),Word(target_privilege),Word(interrupts),Word(time),Word(interrupt_boundary),Word(virtualized),Word(next_virtualized),Word(target_virtualized),Word(guest_valid),Word(htval),Word(htinst),Word(hpm_enabled),Word(hpm_counter),Word(hpm_overflow),Word(interrupt_accept),Word(interrupt_kill)});
  });
}
extern "C" void rhodium_rv2wide_completion(std::int64_t instance, std::int64_t index, std::int64_t valid, std::int64_t pc, std::int64_t rd, std::int64_t write, std::int64_t data) noexcept {
  dpi_receive_adapter<HartAdapter>([&](HartAdapter& adapter, Collector& c) {
    adapter.capture(c.sample(),Word(instance),c.epoch(Word(instance)),CompletionSample{Word(index),Word(valid),Word(pc),Word(rd),Word(write),Word(data)});
  });
}
extern "C" void rhodium_rv2wide_physical(std::int64_t instance, std::int64_t request_valid, std::int64_t request_address, std::int64_t pipeline_valid, std::int64_t pipeline_address, std::int64_t fragment_valid, std::int64_t fragment_address, std::int64_t fragment_virtual, std::int64_t fragment_mask, std::int64_t fragment_data, std::int64_t fragment_response, std::int64_t fragment_response_data, std::int64_t store_ack) noexcept {
  dpi_receive_adapter<HartAdapter>([&](HartAdapter& adapter, Collector& c) {
    adapter.capture(c.sample(),Word(instance),c.epoch(Word(instance)),PhysicalSample{Word(request_valid),Word(request_address),Word(pipeline_valid),Word(pipeline_address),Word(fragment_valid),Word(fragment_address),Word(fragment_virtual),Word(fragment_mask),Word(fragment_data),Word(fragment_response),Word(fragment_response_data),Word(store_ack)});
  });
}
