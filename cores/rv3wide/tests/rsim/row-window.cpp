// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include "test-sites.h"

using Row = std::array<std::uint32_t,4>;
using Word = std::uint64_t;
constexpr unsigned return_slots = 12;
unsigned stalled_results = 0, granted_results = 0;
extern "C" void observe_load_grant(Word resetting, Word valid, Word ready, Word row,
                                   Word write_valid, Word write_ready, Word destination) {
  if (resetting) return;
  CHECK(bool(valid && ready) == bool(write_valid && write_ready));
  if (valid && ready) { CHECK(row == destination); ++granted_results; }
  if (valid && !ready) ++stalled_results;
}
constexpr Row data(unsigned r) { return {0x44556600u+r,0xfedcba98u-r,r,0x77889900u+r}; }

std::uint64_t next_event(unsigned site) {
  const auto& nodes=rheg::graph().nodes;
  return std::count_if(nodes.begin(),nodes.end(),[&](const auto& n){return n.first.site==site;});
}

std::set<std::uint64_t> parent_sequences(rheg::Ref child, unsigned site) {
  std::set<std::uint64_t> refs;
  for(const auto& [parent,target]:rheg::graph().edges) if(target.site==child.site && target.sequence==child.sequence) {
    CHECK(parent.site==site);
    refs.insert(parent.sequence);
  }
  return refs;
}

void offer_operands(bool store) {
  prepare_in.pvalid=1;
  prepare_in.pbits=store ? launch_1_in.pbits.pissue : launch_0_in.pbits.pissue;
}

// Hold both replies until issue closes, then stall the VRF while both arrive.
// The first two masks differ; the final two rows take no cache or VS3 access.
void exercise(bool store, bool masked) {
  auto& launch_in = store ? launch_1_in : launch_0_in;
  auto& launch_out = store ? launch_1_out : launch_0_out;
  constexpr auto sequence = row_sites::vector_store_sequence, agen = row_sites::vector_store_agen;
  const auto first_row = next_event(sequence), first_agen = next_event(agen);
  const auto load_request = next_event(row_sites::vector_load_agen);
  const auto load_launch = next_event(row_sites::fixture_launch0);
  const auto prepare = next_event(row_sites::fixture_prepare);
  const unsigned start = masked ? 1 : 0;
  launch_in.pbits = {};
  launch_in.pbits.pissue.pdescriptor.pstate.pvl = masked ? 59 : 32;
  launch_in.pbits.pissue.pdescriptor.pstate.pvstart = start;
  launch_in.pbits.pissue.pdescriptor.pstate.pvtype = 1; // e8,m2
  launch_in.pbits.pissue.pdescriptor.pcontrol.pstore = store;
  launch_in.pbits.pissue.pdescriptor.pmasked = masked;
  launch_in.pbits.pissue.pdescriptor.ppc = 0x1000 + 4 * masked + 8 * store;
  const bool aliases_v0 = store && masked;
  launch_in.pbits.pissue.pdescriptor.pinstruction = (aliases_v0 ? 0u : 8u) << 7;
  launch_in.pbits.pissue.pdescriptor.pscalar = 0x3ff0;
  launch_in.pbits.pissue.powner=3;
  launch_in.pbits.ppages[0]=0x60; launch_in.pbits.ppages[1]=0x90;
  launch_in.pvalid=1;
  offer_operands(store);
  if (!store) {
    const auto vd=std::uint64_t(masked ? 15 : 3)<<16;
    launch_in.pvalid=0; chain_in.polder_uwrites=1;
    eval(); CHECK(prepare_out.pready); tick_model(); prepare_in.pvalid=0;
    for (unsigned n=0;n<4;++n) {
      eval(); CHECK(!mask_0_out.psample.pvalid && !memory_out.prequest.pvalid && !issued_out.pvalid);
      CHECK(chain_out.powner==3 && chain_out.punread_uv0==masked && chain_out.punwritten_uvd==vd);
      tick_model();
    }
    launch_in.pvalid=1;
  }
  eval(); CHECK(launch_out.pready && (!store || prepare_out.pready)); tick_model();
  launch_in.pvalid=prepare_in.pvalid=0;
  chain_in.polder_uwrites=0;

  unsigned requests=0, responses=0, writes=0, tails=0, finished_count=0, source_reads=0;
  unsigned first_request=0, first_offer=0, first_write=0;
  std::array<unsigned,2> masks = masked ? std::array<unsigned,2>{0x1042,0xa801}
                                        : std::array<unsigned,2>{0xffff,0xffff};
  bool source_return=false;
  unsigned source_row=0;
  unsigned predicate_samples=0;
  const unsigned source_base=aliases_v0 ? 0 : 16;
  std::uint64_t unread=store ? std::uint64_t(masked ? 15 : 3)<<source_base : 0;
  unsigned predicate_claim=masked;
  const Row predicate{0xa8011043u,0,0,0};
  auto source = [&](unsigned r) { return aliases_v0 && r==0 ? predicate : data(r); };
  static std::uint64_t return_serial = 0, write_serial = 0;
  const auto check_transfer = [&](unsigned site, std::uint64_t& serial, bool fired, unsigned row) {
    const rheg::Ref ref{site, serial};
    const auto& graph = rheg::graph();
    CHECK(graph.nodes.contains(ref) == fired);
    if (!fired) return;
    CHECK(graph.field(ref, "row").unsigned_value() == row);
    CHECK(graph.field(ref, "owner").unsigned_value() == 3);
    CHECK(graph.field(ref, "pc").unsigned_value() == launch_in.pbits.pissue.pdescriptor.ppc);
    ++serial;
  };
  for (unsigned t=1;t<150;++t) {
    read_in.pready=1;
    mask_0_in.pdata.words=mask_1_in.pdata.words=predicate;
    read_result_in.pvalid=source_return;
    read_result_in.pbits.words=source(source_row);
    // Unmasked loads have an always-ready request port: demand consecutive accepts.
    memory_in.prequest.pready = !masked || (first_offer && t>=first_offer+5);
    const bool offer_reply = tails && responses<2 && t>40;
    memory_in.pload_udata.pvalid = offer_reply && !store;
    memory_in.pstore_uack.pvalid = offer_reply && store;
    memory_in.pload_udata.pbits.words=data(responses);
    write_in.pready = first_write && t>=first_write+8;
    eval();
    CHECK(store_reads_out.punread_uvs3==unread && store_reads_out.punread_uv0==(store ? predicate_claim : 0));
    CHECK(chain_out.punread_uv0==(store ? 0 : predicate_claim));
    if (store && (unread || predicate_claim)) CHECK(store_reads_out.powner==3);
    if (source_return) unread &= ~(UINT64_C(1)<<(source_base+source_row));
    const bool sampled=(store ? mask_1_out : mask_0_out).psample.pvalid;
    if (t==1) CHECK(sampled==masked);
    if (sampled) {
      // Rows 2 and 3 skip VS3. All four rows use the same v0 shadow row,
      // including after physical row 0 has already been captured as VS3.
      if (store && predicate_samples>=2) unread &= ~(UINT64_C(1)<<(source_base+predicate_samples));
      if (++predicate_samples==4) predicate_claim=0;
    }
    CHECK(busy);
    if (!store) CHECK(prepare_out.pready==finished_out.pvalid);
    if (memory_out.prequest.pvalid) {
      if (!first_offer) first_offer=t;
      const auto& req=memory_out.prequest.pbits;
      CHECK(requests<2 && req.paddress==(requests ? 0x90000 : 0x60ff0));
      CHECK(req.pbyte_umask==masks[requests] && bool(req.pstore)==store);
      if (store) CHECK(req.pdata.words==source(requests));
      if (memory_in.prequest.pready) {
        CHECK(!responses);
        if (!requests) first_request=t;
        else if (!masked && !store) CHECK(t==first_request+1);
        ++requests;
      }
    }
    if (issued_out.pvalid) { CHECK(issued_out.pbits.powner==3 && requests==2 && !responses); ++tails; }
    const bool returned = offer_reply && (store ? memory_out.pstore_uack.pready : memory_out.pload_udata.pready);
    const unsigned returned_row = 16 + responses;
    if (returned) ++responses;
    // Returned data or an occupied, stalled VRF port is not a release.
    // Ignore the two empty tail rows; they can release without a grant.
    const auto vd=chain_out.punwritten_uvd;
    const unsigned remaining=store ? 0 : (3u & (3u<<writes));
    CHECK(((vd>>16)&3u)==remaining);
    if (!store && t==1) CHECK(chain_out.powner==3 && vd==(std::uint64_t(masked ? 15 : 3)<<16));
    if (t>1 && tails && !issued_out.pvalid) CHECK(vd==(std::uint64_t(remaining)<<16));
    if (write_out.pvalid) {
      if (!first_write) first_write=t;
      CHECK(!store && writes<2 && write_out.pbits.paddress==16+writes);
      CHECK(write_out.pbits.pdata.words==data(writes));
      for (unsigned b=0;b<16;++b)
        CHECK(((write_out.pbits.pmask.words[b/4]>>(8*(b%4)))&255)==((masks[writes]&(1u<<b)) ? 255u:0u));
      if (write_in.pready) { CHECK(responses==2); ++writes; }
    }
    if (finished_out.pvalid) {
      CHECK(finished_out.pbits.powner==3 && tails==1 && responses==2 && writes==(store ? 0u:2u));
      ++finished_count;
    }
    source_return=read_out.pvalid && read_in.pready;
    if (source_return) { CHECK(store && read_out.pbits==source_base+source_reads); source_row=source_reads++; }
    const bool written = write_out.pvalid && write_in.pready;
    const unsigned destination = write_out.pbits.paddress;
    tick_model();
    check_transfer(row_sites::vector_load_return, return_serial, !store && returned, returned_row);
    check_transfer(row_sites::vector_load_sequence, write_serial, written, destination);
    if (finished_count) break;
  }
  eval();
  CHECK(finished_count==1 && !busy && launch_out.pready && !finished_out.pvalid && !issued_out.pvalid);
  CHECK(source_reads==(store ? 2u:0u));
  if (store) {
    CHECK(next_event(sequence) == first_row + (masked ? 4 : 2));
    for (auto row=first_row; row<next_event(sequence); ++row)
      CHECK(parent_sequences({sequence,row},row_sites::fixture_prepare)==std::set<std::uint64_t>{prepare});
    CHECK(next_event(agen) == first_agen + 2);
    for (unsigned i=0; i<2; ++i)
      CHECK(parent_sequences({agen, first_agen+i}, sequence) == std::set<std::uint64_t>{first_row+i});
  } else {
    CHECK(next_event(row_sites::vector_load_agen)==load_request+2);
    for (unsigned i=0; i<2; ++i) {
      const rheg::Ref child{row_sites::vector_load_agen,load_request+i};
      const auto &edges=rheg::graph().edges;
      CHECK(!rheg::graph().nodes.at(child).ancestry_unknown);
      CHECK(edges.contains({{row_sites::fixture_prepare,prepare},child})==masked);
      CHECK(edges.contains({{row_sites::fixture_launch0,load_launch},child}));
    }
  }
}

// VLAQ delivery does not release a stalled VRF write or allow owner reuse.
void single_load(bool fully_masked) {
  launch_0_in={}; memory_in={}; write_in={}; chain_in={};
  memory_in.prequest.pready=1;
  launch_0_in.pbits.pissue.powner=3; launch_0_in.pbits.pissue.pdescriptor.pstate.pvl=16; launch_0_in.pbits.pissue.pdescriptor.pinstruction=8<<7;
  launch_0_in.pbits.pissue.pdescriptor.pmasked=fully_masked;
  mask_0_in.pdata={};
  launch_0_in.pvalid=1; offer_operands(false); eval(); CHECK(launch_0_out.pready && prepare_out.pready); tick_model();
  prepare_in.pvalid=launch_0_in.pvalid=0;
  if (fully_masked) {
    const std::array sites{row_sites::vector_load_agen, row_sites::vector_load_return, row_sites::vector_load_sequence};
    const std::array before{next_event(sites[0]), next_event(sites[1]), next_event(sites[2])};
    for (unsigned wait=0; ; ++wait) {
      eval(); CHECK(wait<20 && !memory_out.prequest.pvalid && !write_out.pvalid);
      const bool finished=finished_out.pvalid;
      tick_model();
      if (finished) break;
    }
    for (unsigned i=0; i<sites.size(); ++i) CHECK(next_event(sites[i])==before[i]);
    return;
  }
  eval(); CHECK(memory_out.prequest.pvalid && issued_out.pvalid); tick_model();
  memory_in.pload_udata.pvalid=1; memory_in.pload_udata.pbits.words=data(0);
  eval(); CHECK(memory_out.pload_udata.pready); tick_model(); memory_in.pload_udata.pvalid=0;
  eval(); CHECK(delivered_out.pvalid && delivered_out.pbits.powner==3); tick_model();
  for (unsigned n=0;n<5;++n) {
    eval(); CHECK(write_out.pvalid && launch_0_out.pready && !prepare_out.pready && !finished_out.pvalid && !delivered_out.pvalid);
    CHECK(write_out.pbits.pdata.words==data(0)); tick_model();
  }
  write_in.pready=1; eval();
  CHECK(write_out.pvalid && prepare_out.pready && finished_out.pvalid && finished_out.pbits.powner==3);
  tick_model();
  eval(); CHECK(launch_0_out.pready);
}

// Older unaligned load and younger aligned load overwrite the same register.
// Issue all four requests before any reply, then accept all replies with the
// VRF blocked. Neither formatting, claims nor the write owner may switch early.
void load_handoff(bool stalled_launch) {
  const auto first_return=next_event(row_sites::vector_load_return);
  const auto first_write=next_event(row_sites::vector_load_sequence);
  launch_0_in={}; prepare_in={}; memory_in={}; write_in={}; chain_in={};
  memory_in.prequest.pready=1; oldest_owner=3;
  auto offer=[&](unsigned owner,unsigned addr,unsigned length) {
    auto& issue=launch_0_in.pbits.pissue;
    issue.powner=owner; issue.pdescriptor.pscalar=addr;
    launch_0_in.pbits.ppages[0]=owner==3 ? 0x60 : 0x43;
    launch_0_in.pbits.ppages[1]=0x90;
    issue.pdescriptor.pstate.pvl=length; issue.pdescriptor.pinstruction=8<<7;
    launch_0_in.pvalid=1; offer_operands(false);
  };
  unsigned requests=0, returns=0, writes=0, finished=0, delivered=0;
  unsigned tail_cycle=0, tail_stalls=0;
  const std::array<unsigned,4> addresses{0x60ff0,0x90000,0x43040,0x43050};
  const std::array<unsigned,2> owners{3,0}; // Wrap owner IDs at the handoff.
  offer(3,0x3ff8,16);
  for(unsigned t=0;t<80 && finished<2;++t) {
    const unsigned launch_b=stalled_launch ? 20 : 1;
    if(t==launch_b) offer(0,64,32); // Reserve B before A has issued even its first beat.
    memory_in.prequest.pready=t>=5 && (stalled_launch || requests!=1 || tail_stalls==3);
    memory_in.pload_udata.pvalid=returns<requests && t>=16 && (stalled_launch || requests==4);
    memory_in.pload_udata.pbits.words=data(returns);
    write_in.pready=t>=32 && (!stalled_launch || t!=33);
    eval();
    const bool launched=launch_0_in.pvalid && launch_0_out.pready;
    const bool prepared=prepare_in.pvalid && prepare_out.pready;
    if(t==0) CHECK(prepared);
    // Hold the outgoing split row until grant. Accept B on that edge and
    // present B's first row immediately, even if the VRF stalls again.
    if(t>0 && t<32) CHECK(!prepared && !finished_out.pvalid);
    if(t==32) CHECK(prepared && write_out.pvalid && finished_out.pvalid && chain_out.powner==3);
    if(t==33) CHECK(write_out.pvalid && chain_out.powner==0 && chain_out.punwritten_uvd==(3u<<16));
    if(t==34+unsigned(stalled_launch)) CHECK(write_out.pvalid && finished_out.pvalid);
    if(t==launch_b) CHECK(!prepared && launched);
    if(stalled_launch && t==launch_b) CHECK(write_out.pvalid && !write_in.pready && returns==2);
    if(!stalled_launch && t==1) CHECK(!requests && !returns);
    if(!stalled_launch && requests==1) CHECK(memory_out.prequest.pvalid);
    if(memory_out.prequest.pvalid) {
      CHECK(requests<4 && memory_out.prequest.pbits.paddress==addresses[requests]);
      if(stalled_launch && requests==2) CHECK(write_out.pvalid && !write_in.pready && !prepare_out.pready);
      if(!stalled_launch) {
        if(requests==1 && !memory_in.prequest.pready) ++tail_stalls;
        if(requests==1 && memory_in.prequest.pready) { CHECK(tail_stalls==3); tail_cycle=t; }
        if(requests==2) CHECK(t==tail_cycle+1 && !returns && memory_in.prequest.pready);
      }
      if(memory_in.prequest.pready) ++requests;
    }
    if(memory_in.pload_udata.pvalid && memory_out.pload_udata.pready) ++returns;
    if(delivered_out.pvalid) { CHECK(delivered<2 && delivered_out.pbits.powner==owners[delivered]); ++delivered; }
    if(write_out.pvalid) {
      CHECK(writes<3 && chain_out.powner==owners[writes!=0]);
      CHECK(write_out.pbits.paddress==(writes==2 ? 17 : 16));
      const Row first{data(0)[2],data(0)[3],data(1)[0],data(1)[1]};
      CHECK(write_out.pbits.pdata.words==(writes ? data(writes+1) : first));
      if(write_in.pready) { CHECK(returns==4); ++writes; }
    }
    if(t==30) {
      CHECK(returns==4 && !writes && !finished && write_out.pvalid && unavailable[0]);
      CHECK(chain_out.powner==3 && chain_out.punwritten_uvd==(1u<<16));
    }
    if(finished_out.pvalid) {
      CHECK(finished_out.pbits.powner==owners[finished] && writes==(finished ? 3u : 1u));
      ++finished;
    }
    tick_model();
    if(launched) launch_0_in.pvalid=0;
    if(prepared) prepare_in.pvalid=0;
  }
  eval(); CHECK(!busy && finished==2 && delivered==2 && writes==3);
  // The outgoing write consumes both split fragments, not B's first return.
  for (unsigned i=0;i<3;++i) {
    const rheg::Ref child{row_sites::vector_load_sequence,first_write+i};
    const auto parents=parent_sequences(child,row_sites::vector_load_return);
    if (!i) CHECK((parents==std::set<std::uint64_t>{first_return,first_return+1}));
    else CHECK(parents==std::set<std::uint64_t>{first_return+i+1});
  }
}

// Fill the physical queue independently of its operand sequencer. Every
// footprint, including the upper slots, must block a scalar alias until delivery.
void physical_queue_depth(bool store) {
  launch_0_in={}; launch_1_in={}; prepare_in={}; memory_in={}; write_in={};
  chain_in={}; read_result_in={}; oldest_owner=0;
  auto& launch=store ? launch_1_in : launch_0_in;
  auto& ready=store ? launch_1_out : launch_0_out;
  auto& probe=store ? launch_0_in : launch_1_in;
  const auto page=[](unsigned i) -> Word { return (Word(i&1)<<20) | (0x20+i); };
  auto select=[&](auto& port, bool is_store, unsigned i) {
    port.pbits={};
    port.pbits.ppages[0]=page(i);
    auto& issue=port.pbits.pissue;
    issue.powner=i%4;
    issue.pdescriptor.pcontrol.pstore=is_store;
    issue.pdescriptor.pmasked=!is_store;
    mask_0_in.pdata.words.fill(~0u);
    issue.pdescriptor.pstate.pvl=16;
    issue.pdescriptor.pscalar=64*i;
    issue.pdescriptor.pinstruction=8u<<7;
  };
  probe_kind=!store; read_in.pready=write_in.pready=memory_in.prequest.pready=1;
  for (unsigned i=0;i<4;++i) {
    select(launch,store,i); launch.pvalid=1;
    eval(); CHECK(ready.pready); tick_model();
  }
  launch.pvalid=0;
  for (unsigned i=0;i<=4;++i) {
    select(probe,!store,i); eval(); CHECK(bool(probe_conflict)==(i<4));
  }
  for (unsigned i=0;i<=4;++i) {
    select(launch,store,i); select(probe,!store,i); offer_operands(store);
    eval(); CHECK(prepare_out.pready && probe_conflict); tick_model(); prepare_in.pvalid=0;
    bool sent=false,replied=false,delivered=false,finished=false,held=false,wrapped=false;
    for (unsigned t=0;t<40 && !(finished && delivered);++t) {
      // Wrap allocation into the first released slot while the second entry
      // still owns a stalled request. Its cursor must not follow allocation.
      const bool wrap=i==1 && held && !wrapped;
      if (wrap) { select(launch,store,4); launch.pvalid=1; }
      memory_in.prequest.pready=i!=1 || wrapped;
      const bool offer_reply = sent && !replied && t>=10;
      memory_in.pload_udata.pvalid = offer_reply && !store;
      memory_in.pstore_uack.pvalid = offer_reply && store;
      eval(); CHECK(bool(probe_conflict)==!delivered);
      if (wrap) CHECK(ready.pready && memory_out.prequest.pvalid);
      if (memory_out.prequest.pvalid) {
        CHECK(!sent && memory_out.prequest.pbits.paddress==page(i)*4096+64*i);
        sent=memory_in.prequest.pready;
        held=!sent;
      }
      if (offer_reply && (store ? memory_out.pstore_uack.pready : memory_out.pload_udata.pready)) replied=true;
      if (delivered_out.pvalid) {
        CHECK(replied && !delivered && delivered_out.pbits.powner==i%4); delivered=true;
      }
      if (finished_out.pvalid) { CHECK(!finished && finished_out.pbits.powner==i%4); finished=true; }
      const bool read=read_out.pvalid;
      tick_model(); read_result_in.pvalid=read; launch.pvalid=0;
      wrapped |= wrap;
    }
    eval(); CHECK(sent && delivered && finished && !probe_conflict && (i!=1 || wrapped));
    memory_in.pload_udata.pvalid=memory_in.pstore_uack.pvalid=0;
  }
}

// Hold A's split tail with B's VS3 data queued. B must transfer on the next
// cycle after that tail. The aliased load C still waits for B's own ACK.
void store_handoff() {
  launch_0_in={}; launch_1_in={}; prepare_in={}; memory_in={}; write_in={};
  read_result_in={}; chain_in={}; oldest_owner=3; read_in.pready=1;
  unsigned requests=0, replies=0, deliveries=0, finishes=0;
  unsigned prepared=0, reads=0, tail_cycle=0, tail_stalls=0;
  const std::array<unsigned,3> ids{3,0,1}, addrs{8,64,64};
  const std::array<unsigned,4> beats{0,16,64,64}, masks{0xff00,0xff,0xffff,0xffff};
  for(unsigned t=0;t<80 && finishes<3;++t) {
    if(t<3) {
      auto& launch=t==2 ? launch_0_in : launch_1_in;
      launch={}; launch.pvalid=1;
      auto& cmd=launch.pbits.pissue;
      cmd.powner=ids[t]; cmd.pdescriptor.pscalar=addrs[t];
      cmd.pdescriptor.pstate.pvl=16; cmd.pdescriptor.pcontrol.pstore=t<2;
      cmd.pdescriptor.pinstruction=8<<7;
    }
    prepare_in.pvalid=prepared<3 && prepared<=t;
    if(prepare_in.pvalid) {
      auto& cmd=prepare_in.pbits; cmd={}; cmd.powner=ids[prepared];
      cmd.pdescriptor.pscalar=addrs[prepared]; cmd.pdescriptor.pstate.pvl=16;
      cmd.pdescriptor.pcontrol.pstore=prepared<2; cmd.pdescriptor.pinstruction=8<<7;
    }
    memory_in.prequest.pready=t>=10 && (requests!=1 || tail_stalls==3);
    const bool offer_reply = (t==29 || t==30 || t==40 || (t>=45 && requests==4 && replies==3));
    const bool reply_store = replies<3;
    memory_in.pload_udata.pvalid = offer_reply && !reply_store;
    memory_in.pstore_uack.pvalid = offer_reply && reply_store;
    write_in.pready=t>=50;
    eval();
    if(t<3) CHECK(t==2 ? launch_0_out.pready : launch_1_out.pready);
    if(prepare_in.pvalid && prepare_out.pready) ++prepared;
    if(t==29) CHECK(requests==3 && !replies);
    if(requests==1) CHECK(memory_out.prequest.pvalid);
    if(memory_out.prequest.pvalid) {
      const auto& req=memory_out.prequest.pbits;
      CHECK(requests<4 && req.paddress==beats[requests] && req.pbyte_umask==masks[requests]);
      CHECK(bool(req.pstore)==(requests<3));
      if(requests==1 && !memory_in.prequest.pready) ++tail_stalls;
      if(requests==1 && memory_in.prequest.pready) { CHECK(tail_stalls==3); tail_cycle=t; }
      if(requests==0) CHECK(req.pdata.words[2]==data(0)[0] && req.pdata.words[3]==data(0)[1]);
      if(requests==1) CHECK(req.pdata.words[0]==data(0)[2] && req.pdata.words[1]==data(0)[3]);
      if(requests==2) CHECK(t==tail_cycle+1 && !replies && req.pdata.words==data(1));
      if(requests==3) CHECK(replies==3);
      if(memory_in.prequest.pready) ++requests;
    }
    if(offer_reply) { CHECK((reply_store ? memory_out.pstore_uack.pready : memory_out.pload_udata.pready)); ++replies; }
    if(delivered_out.pvalid) { CHECK(deliveries<3 && delivered_out.pbits.powner==ids[deliveries]); ++deliveries; }
    if(finished_out.pvalid) { CHECK(finished_out.pbits.powner==ids[finishes]); ++finishes; }
    bool read=read_out.pvalid && read_in.pready;
    tick_model(); read_result_in.pvalid=read; launch_0_in.pvalid=launch_1_in.pvalid=prepare_in.pvalid=0;
    if(read) read_result_in.pbits.words=data(reads++);
  }
  eval(); CHECK(!busy && deliveries==3 && finishes==3 && replies==4 && reads==2);
}

// Reconstruct byte ownership independently of the merger. The 20-byte case
// flushes its last row from carry alone; 32 bytes share the middle return.
// At e64 with two fields, each field visit uses only one side of that merge.
void displaced_lineage(unsigned length, bool segmented=false) {
  constexpr auto a=row_sites::vector_load_agen, r=row_sites::vector_load_return, w=row_sites::vector_load_sequence;
  const auto agen=next_event(a), reply=next_event(r), write=next_event(w);
  launch_0_in={}; memory_in={}; write_in={}; chain_in={};
  auto& d=launch_0_in.pbits.pissue.pdescriptor;
  d.pscalar=8; d.pstate.pvl=segmented ? length/16 : length; d.pinstruction=8u<<7;
  if(segmented) { d.pcontrol.pmemory_unf=1; d.pcontrol.pmemory_udata_ueew=3; d.pstate.pvtype=3u<<3; }
  launch_0_in.pbits.pissue.powner=2;
  launch_0_in.pvalid=1; offer_operands(false); eval();
  CHECK(launch_0_out.pready && prepare_out.pready);
  tick_model(); prepare_in.pvalid=launch_0_in.pvalid=0;
  unsigned sent=0,returned=0,written=0; bool done=false;
  for(unsigned t=0;t<80 && !done;++t) {
    memory_in.prequest.pready=t>=4;
    memory_in.pload_udata.pvalid=t>=10 && returned<sent;
    memory_in.pload_udata.pbits.words=data(returned);
    write_in.pready=t>=18;
    eval();
    if(memory_out.prequest.pvalid && memory_in.prequest.pready) {
      CHECK(memory_out.prequest.pbits.paddress==16u*sent); ++sent;
    }
    returned+=memory_in.pload_udata.pvalid && memory_out.pload_udata.pready;
    written+=write_out.pvalid && write_in.pready;
    done=finished_out.pvalid;
    tick_model();
  }
  constexpr unsigned visit_bytes=16;
  CHECK(done && sent==(8+length+15)/16 && returned==sent && written==(length+visit_bytes-1)/visit_bytes);
  for(unsigned i=0;i<returned;++i) {
    CHECK(parent_sequences({r,reply+i},a)==std::set<std::uint64_t>{agen+i});
  }
  for(unsigned i=0;i<written;++i) {
    std::set<std::uint64_t> expected;
    for(unsigned byte=0;byte<length;++byte)
      if((segmented ? byte/8%2 : byte/visit_bytes)==i) expected.insert(reply+(8+byte)/16);
    CHECK(parent_sequences({w,write+i},r)==expected);
  }
}

// A displaced contiguous store can join two rows. A resolved halfword
// splits one row across two requests. A scatter reuses its captured VS3
// for a subsequent element in the same row without a second register read.
enum class StorePath { contiguous, resolved, scatter };
void store_lineage(StorePath path, std::uint32_t predicate=UINT32_MAX) {
  const bool element = path != StorePath::contiguous;
  const bool scatter = path == StorePath::scatter;
  constexpr auto agen = row_sites::vector_store_agen;
  const auto sequence = scatter ? row_sites::scatter_capture : row_sites::vector_store_sequence;
  const auto first = next_event(sequence), request = next_event(agen);
  const auto parent = scatter ? row_sites::fixture_launch1 : row_sites::fixture_prepare;
  const auto descriptor = next_event(parent);
  launch_1_in={}; memory_in={}; read_result_in={}; checked_element_in={};
  auto& issue=launch_1_in.pbits.pissue;
  auto& d=issue.pdescriptor;
  issue.powner=2;
  issue.pkind=scatter ? 6 : (element ? 4 : 0); // ResolvedStream, Resolved, Contiguous.
  d.pmasked=predicate!=UINT32_MAX;
  mask_1_in.pdata.words={predicate,0,0,0};
  d.pscalar=element ? 15 : 8;
  d.pstate.pvl=element ? 2 : 32;
  d.pstate.pvtype=element ? 8 : 0;
  d.pinstruction=8u<<7;
  d.pcontrol.pmemory=1;
  d.pcontrol.pstore=1;
  d.pcontrol.pmemory_udata_ueew=element ? 1 : 0;
  stream_live=stream_store=scatter;
  stream_owner=issue.powner;
  launch_1_in.pvalid=1;
  if (!scatter) offer_operands(true);
  eval(); CHECK(launch_1_out.pready && (scatter || prepare_out.pready));
  tick_model(); prepare_in.pvalid=launch_1_in.pvalid=0;
  unsigned sent=0, returned=0, reads=0;
  const unsigned expected=element && !scatter ? 2 : 3;
  bool continued=false, done=false;
  for (unsigned t=0; t<100 && !done; ++t) {
    read_in.pready=1;
    memory_in.prequest.pready=t>8 && t%3!=0;
    memory_in.pstore_uack.pvalid=returned<sent;
    checked_element_in.pvalid=scatter && !continued && sent==2;
    checked_element_in.pbits.paddress=20;
    checked_element_in.pbits.prow=16;
    checked_element_in.pbits.poffset=2;
    eval();
    continued |= checked_element_in.pvalid && checked_element_out.pready;
    if (memory_out.prequest.pvalid && memory_in.prequest.pready) {
      CHECK(sent<expected && memory_out.prequest.pbits.pstore);
      ++sent;
    }
    returned+=memory_in.pstore_uack.pvalid && memory_out.pstore_uack.pready;
    const bool reading=read_out.pvalid && read_in.pready;
    reads+=reading;
    done=scatter ? returned==expected : finished_out.pvalid;
    tick_model(); read_result_in.pvalid=reading;
  }
  stream_live=stream_store=0; checked_element_in={}; memory_in={}; read_result_in={};
  CHECK(done && sent==expected && returned==sent && reads==(element ? 1u : 2u));
  CHECK(next_event(sequence)==first+reads && next_event(agen)==request+sent);
  for (unsigned i=0; i<reads; ++i)
    CHECK(parent_sequences({sequence,first+i},parent)==std::set<std::uint64_t>{descriptor});
  for (unsigned i=0; i<sent; ++i) {
    std::set<std::uint64_t> parents;
    if (element) parents.insert(first);
    else for (unsigned byte=0; byte<32; ++byte) {
      if ((8+byte)/16==i && ((predicate>>byte)&1))
        parents.insert(first+byte/16);
    }
    CHECK(parent_sequences({agen,request+i},sequence)==parents);
  }
  tick_model();
}

// The seed halfword straddles two physical beats. Later splat writes must
// inherit both parents without a new memory request or a live return.
void splat_lineage() {
  launch_0_in={}; memory_in={}; write_in={}; chain_in={}; splat_in={};
  constexpr unsigned return_site=row_sites::vector_load_return, write_site=row_sites::vector_load_sequence;
  const auto first=next_event(return_site), write=next_event(write_site);
  auto& issue=launch_0_in.pbits.pissue; auto& d=issue.pdescriptor;
  issue.pkind=4; issue.powner=2; d.pscalar=15; d.pstate.pvl=3; d.pstate.pvtype=8;
  d.pinstruction=8u<<7; d.pcontrol.pmemory=1; d.pcontrol.pmemory_uaddressing=1; d.pcontrol.pmemory_udata_ueew=1;
  launch_0_in.pvalid=1; offer_operands(false); eval();
  CHECK(launch_0_out.pready && prepare_out.pready);
  tick_model(); prepare_in.pvalid=launch_0_in.pvalid=0;
  unsigned sent=0,replies=0,writes=0;
  for(unsigned t=0;t<50 && writes<3;++t) {
    memory_in.prequest.pready=1; memory_in.pload_udata.pvalid=replies<sent;
    write_in.pready=t%3!=0;
    splat_in.pvalid=writes>0; splat_in.pbits.prow=16; splat_in.pbits.plane=2*writes; splat_in.pbits.peew=1;
    eval();
    sent+=memory_out.prequest.pvalid;
    replies+=memory_in.pload_udata.pvalid && memory_out.pload_udata.pready;
    writes+=write_out.pvalid && write_in.pready;
    tick_model();
  }
  splat_in.pvalid=0;
  CHECK(sent==2 && replies==2 && writes==3);
  for(unsigned i=0;i<writes;++i) {
    const std::set<std::uint64_t> expected{first,first+1};
    CHECK(parent_sequences({write_site,write+i},return_site)==expected);
  }
}

// Feed three-cycle L1 hit replies, or hold the VRF to fill the registered window.
enum class Window { hit_stream, cold_oldest, younger, promote, masked_oldest };
void writeback_window(Window scenario) {
  constexpr unsigned credits=return_slots, metadata=16, rows=16, claims=(1u<<rows)-1;
  const bool cold=scenario==Window::cold_oldest;
  const bool block_write=scenario!=Window::hit_stream, masked=scenario==Window::masked_oldest;
  oldest_owner=(masked || cold) ? 2 : 1;
  launch_0_in={}; memory_in={}; chain_in={}; write_in={};
  memory_in.prequest.pready=1; write_in.pready=!masked;
  chain_in.polder_uaccesses=std::uint64_t(block_write && !masked && !cold)<<16;
  launch_0_in.pbits.pissue.pdescriptor.pmasked=masked;
  mask_0_in.pdata.words.fill(~0u);
  launch_0_in.pbits.ppages[0]=0x60;
  // Offset the cold load by one byte: 16 logical rows need 17 physical requests.
  launch_0_in.pbits.pissue.pdescriptor.pscalar=cold ? 1 : 0;
  launch_0_in.pbits.pissue.pdescriptor.pstate.pvl=rows*16; launch_0_in.pbits.pissue.pdescriptor.pstate.pvtype=3; // e8,m8
  launch_0_in.pbits.pissue.pdescriptor.pinstruction=8u<<7; launch_0_in.pbits.pissue.powner=2;
  launch_0_in.pvalid=1; offer_operands(false); eval(); CHECK(launch_0_out.pready && prepare_out.pready); tick_model(); prepare_in.pvalid=launch_0_in.pvalid=0;
  unsigned requests=0, responses=0, grants=0, finishes=0;
  constexpr auto agen=row_sites::vector_load_agen, reply=row_sites::vector_load_return;
  const auto first_request=next_event(agen), first_return=next_event(reply);
  unsigned cycle=0, denied_replies=0;
  std::array<unsigned,rows+1> accepted{};
  auto edge=[&] {
    memory_in.pload_udata.pvalid=(!cold || cycle>=metadata+8) && responses<requests && cycle>=accepted[responses]+3;
    memory_in.pload_udata.pbits.words=data(responses);
    eval();
    CHECK(chain_out.punwritten_uvd==(std::uint64_t(claims & (claims<<grants))<<16));
    if (memory_out.prequest.pvalid) {
      CHECK(requests<rows+unsigned(cold) && memory_out.prequest.pbits.paddress==0x60000+16*requests);
      accepted[requests]=cycle;
      if (!block_write || (cold && requests<metadata)) CHECK(cycle==accepted[0]+requests);
      ++requests;
    }
    denied_replies+=memory_in.pload_udata.pvalid && !memory_out.pload_udata.pready;
    responses+=memory_in.pload_udata.pvalid && memory_out.pload_udata.pready;
    if (write_out.pvalid) {
      CHECK(!chain_in.polder_uaccesses && grants<responses && chain_out.powner==2);
      auto expected=data(grants);
      if (cold) {
        for (unsigned i=0;i<expected.size();++i) {
          const auto next=i+1<expected.size() ? expected[i+1] : data(grants+1)[0];
          expected[i]=(expected[i]>>8) | (next<<24);
        }
      }
      CHECK(write_out.pbits.paddress==16+grants && write_out.pbits.pdata.words==expected);
      grants+=write_in.pready;
    }
    finishes+=finished_out.pvalid;
    CHECK(requests-responses<=metadata && responses-grants<=credits);
    if (masked || (oldest_owner!=2 && chain_in.polder_uaccesses)) CHECK(requests-grants<=credits);
    CHECK(!finishes || grants==rows);
    tick_model(); ++cycle;
  };
  if (cold) {
    for (unsigned t=0;t<metadata+8;++t) edge();
    CHECK(requests==metadata && !responses && !grants);
    edge(); CHECK(requests==metadata && responses==1);
    edge(); CHECK(requests==metadata+1);
    for (unsigned t=0;t<rows+12 && !finishes;++t) edge();
    CHECK(responses==rows+1 && grants==rows && finishes==1);
    return;
  }
  if (!block_write) {
    for (unsigned t=0;t<rows+10 && !finishes;++t) edge();
    CHECK(requests==rows && responses==rows && grants==rows && finishes==1);
    return;
  }
  for (unsigned t=0;t<4*rows;++t) edge();
  CHECK(requests==credits && responses==credits && !grants);
  chain_in.polder_uaccesses=0; write_in.pready=0;
  if (!masked) {
    if (scenario==Window::promote) oldest_owner=2;
    for (unsigned t=0;t<metadata+3;++t) edge();
    CHECK(requests==rows && responses==credits && !grants && denied_replies>1);
    CHECK(next_event(reply)==first_return+responses);
    write_in.pready=1;
    for (unsigned t=0;t<rows+12 && !finishes;++t) edge();
    CHECK(grants==rows && finishes==1 && responses==rows);
    CHECK(next_event(reply)==first_return+responses && next_event(agen)==first_request+requests);
    for (unsigned i=0;i<responses;++i) {
      const rheg::Ref parent{agen,first_request+i};
      CHECK(parent_sequences({reply,first_return+i},agen)==std::set<std::uint64_t>{parent.sequence});
      CHECK(rheg::graph().field(parent,"pa").unsigned_value()==0x60000+16*i);
    }
    return;
  }
  for (unsigned t=0;t<8;++t) { eval(); CHECK(write_out.pvalid); edge(); }
  CHECK(requests==credits && !grants);
  write_in.pready=1; edge(); CHECK(requests==credits && grants==1);
  write_in.pready=0; edge(); CHECK(requests==credits+1);
  for (unsigned t=0;t<8;++t) edge();
  CHECK(requests==credits+1 && responses==credits+1 && grants==1);
  write_in.pready=1; for (unsigned t=0;t<3*rows && !finishes;++t) edge();
  CHECK(grants==rows && finishes==1);
}

// Cross either virtual page parity onto nonadjacent PPNs. A peer mapped onto
// The terminal page waits at byte 0, but not byte 1 or an unmapped high alias.
void physical_ranges(bool older_store, bool alias, bool odd_start) {
  auto& launch_in = older_store ? launch_1_in : launch_0_in;
  auto& launch_out = older_store ? launch_1_out : launch_0_out;
  launch_in={}; prepare_in={}; memory_in={}; write_in={}; chain_in={};
  read_result_in={}; read_in.pready=1;
  // The PA uses only the page offset and parity; AGEN tracing still needs the full VA.
  const Word upper=sizeof(launch_in.pbits.pissue.pdescriptor.pscalar)==8 ? UINT64_C(0xffffffc0abc00000) : 0xabc00000;
  const Word base=upper+(odd_start ? 0x3ff0 : 0x2ff0);
  const Word first_page=odd_start ? 0x100060 : 0x60;
  const Word last_page=odd_start ? 0x90 : 0x100090;
  const Word addresses[]={first_page*4096+0xff0, last_page*4096};
  launch_in.pbits.pissue.pdescriptor.pscalar=base;
  launch_in.pbits.pissue.pdescriptor.pstate.pvl=17;
  launch_in.pbits.pissue.pdescriptor.pcontrol.pstore=older_store; launch_in.pbits.pissue.pdescriptor.pinstruction=8<<7;
  launch_in.pbits.pissue.powner=3; launch_in.pbits.ppages[0]=first_page; launch_in.pbits.ppages[1]=last_page;
  launch_in.pvalid=1;
  offer_operands(older_store);
  eval(); CHECK(launch_out.pready && prepare_out.pready); tick_model();
  // Probe the peer without committing it: both directions of the alias
  // comparison holds through delivery; a later VRF grant is not a memory hazard.
  launch_in.pvalid=prepare_in.pvalid=0;
  auto& peer_in = older_store ? launch_0_in : launch_1_in;
  probe_kind=!older_store;
  auto& peer_out = older_store ? launch_0_out : launch_1_out;
  peer_in={};
  peer_in.pbits.pissue.pdescriptor.pscalar=0x8000; peer_in.pbits.pissue.pdescriptor.pstate.pvstart=alias ? 0 : 1;
  peer_in.pbits.pissue.pdescriptor.pstate.pvl=16; peer_in.pbits.pissue.pdescriptor.pcontrol.pstore=!older_store;
  peer_in.pbits.pissue.pdescriptor.pprecertified=1; peer_in.pbits.pissue.pdescriptor.pcertificate.pppn=last_page;
  launch_in.pbits.ppages[0]=0xab; launch_in.pbits.ppages[1]=0xcd;
  launch_in.pbits.pissue.pdescriptor.pscalar ^= 0x1000;
  const auto agen=older_store ? row_sites::vector_store_agen : row_sites::vector_load_agen;
  const auto first_agen=next_event(agen);
  unsigned requests=0,responses=0,grants=0;
  unsigned stalled=0;
  Row held_data{};
  bool delivered=false;
  for (unsigned n=0;n<60;++n) {
    memory_in.prequest.pready=stalled==3;
    const bool offer_reply = n>=20 && responses<requests;
    const bool reply_store = older_store;
    memory_in.pload_udata.pvalid = offer_reply && !reply_store;
    memory_in.pstore_uack.pvalid = offer_reply && reply_store;
    write_in.pready=n>=30;
    for (Word upper : {Word(1)<<20, Word(1)<<21}) {
      peer_in.pbits.ppages[0]=peer_in.pbits.ppages[1]=last_page ^ upper;
      eval(); CHECK(!probe_conflict);
    }
    peer_in.pbits.ppages[0]=peer_in.pbits.ppages[1]=last_page;
    eval();
    CHECK(peer_out.pready && bool(probe_conflict)==(alias && !delivered));
    if (stalled) CHECK(memory_out.prequest.pvalid);
    if (memory_out.prequest.pvalid) {
      const auto& beat=memory_out.prequest.pbits;
      CHECK(requests<2 && beat.paddress==addresses[requests]);
      CHECK(beat.pbyte_umask==(requests ? 1u : 0xffffu) && bool(beat.pstore)==older_store);
      if (!stalled) held_data=beat.pdata.words;
      else if (older_store) CHECK(beat.pdata.words==held_data);
      if (memory_in.prequest.pready) { ++requests; stalled=0; }
      else ++stalled;
    }
    responses+=offer_reply && (reply_store ? memory_out.pstore_uack.pready : memory_out.pload_udata.pready);
    grants+=write_out.pvalid && write_in.pready;
    delivered |= delivered_out.pvalid;
    const bool done=finished_out.pvalid;
    bool reading=read_out.pvalid;
    tick_model();
    read_result_in.pvalid=reading;
    if (done) break;
  }
  eval(); CHECK(requests==2 && responses==2 && grants==(older_store ? 0u : 2u));
  CHECK(!busy && peer_out.pready);
  CHECK(next_event(agen)==first_agen+2);
  for (unsigned i=0;i<2;++i) {
    const rheg::Ref beat{agen,first_agen+i};
    CHECK(rheg::graph().field(beat,"va").unsigned_value()==base+16*i);
    CHECK(rheg::graph().field(beat,"pa").unsigned_value()==addresses[i]);
  }
}

// Both cursors eventually contend. In the store-first case its original
// unaccepted beat must survive displacement, with one transfer and one ACK.
enum class Admission { both, load_only, store_only, uncached_store };
void round_robin_rows(bool hold_store, Admission admission=Admission::both, bool collide=false) {
  reset=1; tick_model(); reset=0;
  oldest_owner=3;
  const auto stalled_before = stalled_results, granted_before = granted_results;
  launch_1_in={}; prepare_in={}; memory_in={}; write_in={}; chain_in={}; read_result_in={};
  read_in.pready=0;
  launch_1_in.pvalid=prepare_in.pvalid=1;
  launch_1_in.pbits.pissue.pdescriptor.pcontrol.pstore=1; launch_1_in.pbits.pissue.pdescriptor.pstate.pvl=32;
  launch_1_in.pbits.pissue.pdescriptor.pscalar=0x3000; launch_1_in.pbits.pissue.pdescriptor.pinstruction=8<<7;
  launch_1_in.pbits.pissue.powner=prepare_in.pbits.powner=3; launch_1_in.pbits.ppages[0]=0x60;
  launch_1_in.pbits.pservice=admission==Admission::uncached_store ? 1 : 0;
  prepare_in.pbits=launch_1_in.pbits.pissue;
  eval(); CHECK(launch_1_out.pready && prepare_out.pready); tick_model();
  prepare_in.pvalid=launch_1_in.pvalid=0;
  Row displaced{};
  if (hold_store) {
    read_in.pready=1;
    read_result_in.pbits.words=data(42);
    for (unsigned n=0;n<10;++n) {
      eval(); const bool capture=read_out.pvalid;
      tick_model(); read_result_in.pvalid=capture;
    }
    eval();
    const auto& req=memory_out.prequest.pbits;
    CHECK(memory_out.prequest.pvalid && !memory_in.prequest.pready && req.pstore);
    CHECK(req.paddress==0x60000 && req.pbyte_umask==0xffff);
    displaced=req.pdata.words;
    CHECK(displaced==data(42));
  }
  launch_0_in=launch_1_in; launch_0_in.pbits.pissue.powner=0; launch_0_in.pvalid=1; launch_0_in.pbits.pissue.pdescriptor.pcontrol.pstore=0;
  launch_0_in.pbits.pservice=0;
  launch_0_in.pbits.pissue.pdescriptor.pscalar=0x7010; launch_0_in.pbits.pissue.pdescriptor.pinstruction=12<<7; launch_0_in.pbits.ppages[0]=0x70;
  offer_operands(false); eval(); CHECK(launch_0_out.pready && prepare_out.pready); tick_model(); prepare_in.pvalid=launch_0_in.pvalid=0;
  unsigned sent=0,received=0,written=0,finished=0;
  std::array<unsigned,4> addresses{0x70010,0x60000,0x70020,0x60010};
  if (admission==Admission::load_only) std::swap(addresses[1],addresses[2]);
  if (admission==Admission::store_only) { std::swap(addresses[0],addresses[1]); std::swap(addresses[2],addresses[3]); }
  const auto is_store=[&](unsigned i) { return addresses.at(i)<0x70000; };
  for (unsigned t=0;t<100 && finished!=3;++t) {
    read_in.pready=hold_store || t>=3;
    // At t=10 RR prefers load. Once that load transfers, RR prefers store
    // at t=11. Deny just the preferred kind for one of those cycles.
    memory_in.pcached_uload_ublocked=admission==Admission::store_only && t==10;
    memory_in.pcached_ustore_ublocked=(admission==Admission::load_only || admission==Admission::uncached_store) && t==11;
    memory_in.prequest.pready=0;
    const bool offer_reply = received<sent && t>=15;
    const bool reply_store = received<4 && is_store(received);
    memory_in.pload_udata.pvalid = offer_reply && !reply_store;
    memory_in.pstore_uack.pvalid = offer_reply && reply_store;
    memory_in.pload_udata.pbits.words=data(received);
    // Grant the first row alongside the last ACK, putting the final VRF
    // write and the store completion on the same edge.
    write_in.pready=collide ? received>=3 : (finished&2)!=0 && stalled_results>stalled_before;
    eval();
    const auto& offer=memory_out.prequest.pbits;
    memory_in.prequest.pready=t>=10 && (offer.pservice!=0 || !(offer.pstore
      ? memory_in.pcached_ustore_ublocked : memory_in.pcached_uload_ublocked));
    eval();
    if (admission!=Admission::both && t>=10 && t<14) CHECK(memory_out.prequest.pvalid && memory_in.prequest.pready);
    if (memory_out.prequest.pvalid && memory_in.prequest.pready) {
      const auto& req=memory_out.prequest.pbits;
      CHECK(sent<4 && req.paddress==addresses[sent] && bool(req.pstore)==is_store(sent));
      if (hold_store && req.paddress==0x60000) CHECK(req.pdata.words==displaced && req.pbyte_umask==0xffff);
      ++sent;
    }
    received+=offer_reply && (reply_store ? memory_out.pstore_uack.pready : memory_out.pload_udata.pready);
    if (write_out.pvalid) {
      CHECK(chain_out.powner==0 && write_out.pbits.paddress==24+written);
      auto beat=std::find(addresses.begin(),addresses.end(),0x70010+16*written);
      CHECK(beat!=addresses.end() && write_out.pbits.pdata.words==data(beat-addresses.begin()));
      written+=bool(write_in.pready);
    }
    if (finished_out.pvalid) {
      if (finished_out.pbits.powner==3) {
        CHECK(std::count_if(addresses.begin(),addresses.begin()+received,[](auto addr){return addr<0x70000;})==2);
        if (collide) CHECK(written==2 && write_out.pvalid && !prepare_out.pready);
        else CHECK(!written);
        finished|=2;
      }
      else {
        CHECK(finished_out.pbits.powner==0 && written==2);
        if (collide) CHECK(finished==2 && !write_out.pvalid && prepare_out.pready);
        finished|=1;
      }
    }
    const bool capture=read_in.pready && read_out.pvalid;
    tick_model(); read_result_in.pvalid=capture;
  }
  CHECK(finished==3 && sent==4 && received==4);
  CHECK(stalled_results > stalled_before && granted_results == granted_before + 2);
}

// Younger hits fill all return slots before the older store's refill. The next
// load reply must not delay the older store ACK.
void independent_row_credits(bool simultaneous) {
  constexpr unsigned ack_slots=16, store_beats=ack_slots+1, load_beats=16;
  launch_0_in={}; launch_1_in={}; prepare_in={}; chain_in={}; read_result_in={};
  memory_in={}; write_in={}; read_in.pready=memory_in.prequest.pready=1;
  oldest_owner=3;
  auto& s=launch_1_in.pbits.pissue;
  s.powner=3; s.pdescriptor.pcontrol.pstore=1; s.pdescriptor.pinstruction=8u<<7;
  s.pdescriptor.pscalar=8; // A displaced e8,m8 group spans 17 physical beats.
  s.pdescriptor.pstate.pvl=256; s.pdescriptor.pstate.pvtype=3;
  launch_1_in.pbits.ppages[0]=0x60;
  auto& l=launch_0_in.pbits.pissue;
  l.powner=0; l.pdescriptor.pinstruction=16u<<7;
  l.pdescriptor.pstate.pvl=16*load_beats; l.pdescriptor.pstate.pvtype=3;
  launch_0_in.pbits.ppages[0]=0x70;
  unsigned stores=0, loads=0, acks=0, returns=0, writes=0, finished=0;
  bool respond=false, allow_ack=false, blocked_load=false;
  auto edge=[&] {
    // Hold load data valid across the ACK burst.
    const bool store_reply=allow_ack && acks<stores;
    const bool load_reply=respond && returns<loads;
    memory_in.pload_udata.pvalid=load_reply;
    memory_in.pstore_uack.pvalid=store_reply;
    memory_in.pload_udata.pbits.words=data(returns);
    eval();
    if (memory_out.prequest.pvalid) {
      const auto& req=memory_out.prequest.pbits;
      if (req.pstore) {
        CHECK(stores<store_beats && req.paddress==0x60000+16*stores);
        CHECK(req.pbyte_umask==(stores==0 ? 0xff00 : stores==store_beats-1 ? 0x00ff : 0xffff));
        ++stores;
      } else { CHECK(loads<load_beats && req.paddress==0x70000+16*loads); ++loads; }
    }
    if (load_reply && !memory_out.pload_udata.pready) blocked_load=true;
    if (load_reply && memory_out.pload_udata.pready) ++returns;
    if (store_reply && memory_out.pstore_uack.pready) ++acks;
    if (write_out.pvalid && write_in.pready) {
      CHECK(write_out.pbits.pdata.words==data(writes)); ++writes;
    }
    if (finished_out.pvalid) {
      const auto owner=finished_out.pbits.powner;
      CHECK(owner==3 ? acks==store_beats : owner==0 && writes==load_beats);
      finished|=1u<<owner;
    }
    const bool read=read_out.pvalid && read_in.pready;
    tick_model(); read_result_in.pvalid=read;
  };
  launch_1_in.pvalid=1; offer_operands(true);
  eval(); CHECK(launch_1_out.pready && prepare_out.pready); edge();
  launch_1_in.pvalid=prepare_in.pvalid=0;
  for (unsigned n=0;n<80;++n) edge();
  CHECK(stores==ack_slots && !acks);
  launch_0_in.pvalid=1; offer_operands(false);
  eval(); CHECK(launch_0_out.pready && prepare_out.pready); edge();
  launch_0_in.pvalid=prepare_in.pvalid=0;
  for (unsigned n=0;n<25;++n) edge();
  CHECK(stores==ack_slots && loads==load_beats && !acks && !writes);
  respond=true;
  if (!simultaneous) {
    for (unsigned n=0;n<32;++n) edge();
    CHECK(returns==return_slots && blocked_load && !acks && !writes);
  }
  allow_ack=true;
  edge(); CHECK(acks==1 && stores==ack_slots); // No same-cycle credit reuse.
  if (simultaneous) CHECK(returns==1);
  edge(); CHECK(stores==store_beats);
  if (simultaneous) CHECK(returns==2 && acks==2);
  for (unsigned n=0;n<60 && !(finished&(1u<<3));++n) edge();
  CHECK(stores==store_beats && acks==store_beats && returns==return_slots && !writes && finished==(1u<<3));
  write_in.pready=1;
  for (unsigned n=0;n<30 && writes<load_beats;++n) edge();
  for (unsigned n=0;n<4;++n) edge();
  CHECK(writes==load_beats && finished==((1u<<3)|1u));
}

// A fills the data FIFO. B and C share one reservation budget behind A even
// though all of A's replies have left the metadata FIFO.
void shared_younger_load_credits() {
  constexpr std::array<unsigned,3> owners{2,3,0}, rows{return_slots,3,return_slots-1}, first{0,rows[0],rows[0]+rows[1]};
  constexpr unsigned total=first[2]+rows[2];
  launch_0_in={}; launch_1_in={}; prepare_in={}; memory_in={}; write_in={};
  chain_in={}; read_result_in={}; oldest_owner=1;
  read_in.pready=memory_in.prequest.pready=1;
  unsigned requests=0, returns=0, writes=0, finishes=0, stores=0, acks=0;
  bool send_ack=false;
  auto owner_index=[&](unsigned beat){return unsigned(beat>=first[1])+unsigned(beat>=first[2]);};
  auto edge=[&] {
    const bool load_reply=returns<requests;
    memory_in.pload_udata.pvalid=load_reply;
    memory_in.pstore_uack.pvalid=send_ack;
    memory_in.pload_udata.pbits.words=data(returns);
    eval();
    if (memory_out.prequest.pvalid) {
      const auto& req=memory_out.prequest.pbits;
      if (req.pstore) { CHECK(!stores && req.paddress==0x70000); ++stores; }
      else {
        const auto i=owner_index(requests);
        CHECK(requests<total && req.paddress==(0x60+i)*4096+16*(requests-first[i]));
        ++requests;
      }
    }
    if (memory_out.pload_udata.pready) returns+=load_reply;
    if (memory_out.pstore_uack.pready) acks+=send_ack;
    if (write_out.pvalid && write_in.pready) {
      const auto i=owner_index(writes);
      CHECK(chain_out.powner==owners[i] && write_out.pbits.paddress==16+writes-first[i]);
      CHECK(write_out.pbits.pdata.words==data(writes));
      for (auto word : write_out.pbits.pmask.words) CHECK(word==~0u);
      ++writes;
    }
    if (finished_out.pvalid && finished_out.pbits.powner!=1) {
      CHECK(finishes<3 && finished_out.pbits.powner==owners[finishes]);
      CHECK(writes==first[finishes]+rows[finishes]); ++finishes;
    }
    const bool capture=read_out.pvalid && read_in.pready;
    tick_model(); read_result_in.pvalid=capture;
  };
  auto select_load=[&](unsigned i) {
    auto& issue=launch_0_in.pbits.pissue;
    issue.powner=owners[i]; issue.pdescriptor.pstate.pvl=16*rows[i];
    issue.pdescriptor.pstate.pvtype=3; issue.pdescriptor.pinstruction=8u<<7;
    launch_0_in.pbits.ppages[0]=0x60+i;
  };
  auto& store=launch_1_in.pbits.pissue;
  store.powner=1; store.pdescriptor.pcontrol.pstore=1; store.pdescriptor.pstate.pvl=16;
  store.pdescriptor.pinstruction=24u<<7; launch_1_in.pbits.ppages[0]=0x70;
  launch_1_in.pvalid=1; offer_operands(true); eval(); CHECK(launch_1_out.pready && prepare_out.pready);
  edge(); launch_1_in.pvalid=prepare_in.pvalid=0;
  for (unsigned n=0;n<12;++n) edge();
  CHECK(stores==1 && !acks);
  chain_in.polder_uaccesses=1u<<16;
  for (unsigned i=0;i<3;++i) {
    select_load(i); launch_0_in.pvalid=1;
    if (!i) offer_operands(false);
    eval(); CHECK(launch_0_out.pready && (i || prepare_out.pready)); edge();
    launch_0_in.pvalid=prepare_in.pvalid=0;
  }
  for (unsigned n=0;n<30;++n) edge();
  CHECK(requests==return_slots && returns==return_slots && !writes); // A still needs an older VRF access.
  chain_in.polder_uaccesses=0;
  for (unsigned n=0;n<30;++n) edge();
  CHECK(requests==2*return_slots && returns==return_slots && !writes); // B reserves three; C gets the remaining nine.
  send_ack=true; edge(); send_ack=false; CHECK(acks==1 && requests==2*return_slots);
  for (unsigned i=0;i<3;++i) {
    if (i) {
      select_load(i); offer_operands(false); eval(); CHECK(prepare_out.pready); edge(); prepare_in.pvalid=0;
    }
    for (unsigned t=0;t<80 && finishes<=i;++t) { write_in.pready=t%3!=0; edge(); }
    CHECK(finishes==i+1);
  }
  CHECK(requests==total && returns==total && writes==total);
}

// A valid offer to an occupied start port must not hide its eligible peer.
// Each head has a real descriptor; only the admitted pair may reach L1D.
void independent_starts(bool older_store) {
  launch_0_in={}; launch_1_in={}; prepare_in={}; memory_in={}; write_in={};
  read_result_in={}; chain_in={}; read_in.pready=0;
  auto& ld=launch_0_in.pbits.pissue.pdescriptor; auto& st=launch_1_in.pbits.pissue.pdescriptor;
  ld.pstate.pvl=st.pstate.pvl=16; ld.pinstruction=8u<<7; st.pinstruction=12u<<7;
  ld.pscalar=0x1000; st.pscalar=0x2000; st.pcontrol.pstore=1;
  ld.pprecertified=st.pprecertified=1; ld.pcertificate.pppn=0x31; st.pcertificate.pppn=0x43;
  launch_0_in.pbits.pissue.powner=2; launch_1_in.pbits.pissue.powner=3;
  launch_0_in.pbits.ppages[0]=0x31; launch_1_in.pbits.ppages[0]=0x43;
  launch_0_in.pvalid=!older_store; launch_1_in.pvalid=older_store;
  offer_operands(older_store);
  eval(); CHECK(prepare_out.pready && (older_store ? launch_1_out.pready : launch_0_out.pready));
  tick_model();
  launch_0_in.pvalid=launch_1_in.pvalid=1; offer_operands(!older_store);
  eval();
  CHECK(bool(launch_0_out.pready)==older_store && bool(launch_1_out.pready)==!older_store);
  CHECK(prepare_out.pready);
  tick_model(); launch_0_in.pvalid=launch_1_in.pvalid=prepare_in.pvalid=0;
  read_in.pready=1;
  unsigned sent=0,returned=0,done=0,seen=0;
  std::array<bool,2> kinds{};
  for (unsigned t=0;t<40 && done!=3;++t) {
    memory_in.prequest.pready=t>4;
    const bool offer_reply = returned<sent;
    const bool reply_store = returned<sent && kinds[returned];
    memory_in.pload_udata.pvalid = offer_reply && !reply_store;
    memory_in.pstore_uack.pvalid = offer_reply && reply_store;
    write_in.pready=1; eval();
    if (memory_out.prequest.pvalid && memory_in.prequest.pready) {
      const auto& r=memory_out.prequest.pbits;
      CHECK(r.paddress==(r.pstore ? 0x43000u : 0x31000u));
      CHECK(!(seen & (1u<<r.pstore))); seen|=1u<<r.pstore; kinds[sent++]=r.pstore;
    }
    returned+=(reply_store ? memory_out.pstore_uack.pready : memory_out.pload_udata.pready) && offer_reply;
    if (finished_out.pvalid) {
      CHECK(finished_out.pbits.powner==2 || finished_out.pbits.powner==3);
      done|=1u<<(finished_out.pbits.powner-2);
    }
    const bool read=read_out.pvalid && read_in.pready;
    tick_model(); read_result_in.pvalid=read;
  }
  CHECK(seen==3 && done==3 && returned==2);
}

int main() {
  return run_test([] {
    rheg::graph().bind_manifest(rheg_generated::manifest());
    reset=1; tick_model(); reset=0;
    for (bool store : {false,true}) for (bool masked : {false,true}) exercise(store,masked);
    single_load(false);
    single_load(true);
    displaced_lineage(20);
    displaced_lineage(32);
    displaced_lineage(32,true);
    load_handoff(false);
    load_handoff(true);
    store_handoff();
    for (bool store : {false,true}) physical_queue_depth(store);
    for (auto scenario : {Window::hit_stream, Window::cold_oldest, Window::younger, Window::promote, Window::masked_oldest})
      writeback_window(scenario);
    for (bool store : {false,true}) for (bool alias : {false,true})
      for (bool odd_start : {false,true}) physical_ranges(store,alias,odd_start);
    for (bool hold_store : {false,true}) round_robin_rows(hold_store);
    round_robin_rows(true,Admission::both,true);
    round_robin_rows(true,Admission::load_only);
    round_robin_rows(true,Admission::store_only);
    round_robin_rows(true,Admission::uncached_store);
    independent_row_credits(false);
    independent_row_credits(true);
    shared_younger_load_credits();
    for (bool store : {false,true}) independent_starts(store);
    splat_lineage();
    store_lineage(StorePath::contiguous);
    store_lineage(StorePath::contiguous,0xff00ffff); // Middle beat uses only carry.
    store_lineage(StorePath::contiguous,0xffff00ff); // Middle beat uses only the live row.
    store_lineage(StorePath::resolved);
    store_lineage(StorePath::scatter);
  });
}
