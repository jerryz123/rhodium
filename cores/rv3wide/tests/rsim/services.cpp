// SPDX-License-Identifier: Apache-2.0
#include "test.hpp"
#include <map>
#include <deque>

using Request = std::remove_cvref_t<decltype(pipeline_out.prequest.pbits.pmemory)>;
Request lookup{}, commit_owner{};
bool lookup_valid = false, slow = false, accepting = true, proof = false;
bool replay_lookup = false;
bool certify_store = false;
bool split_active = false, split_fault = false;
unsigned split_due = 0;
std::remove_cvref_t<decltype(split_in.presponse.pbits)> split_reply{};
std::map<std::uint64_t, std::uint64_t> words, values;
std::map<std::uint64_t, std::uint32_t> original_instructions;
std::map<std::uint64_t, unsigned> lanes, training, training_cycle, mem_cycle;
std::array<std::uint64_t, 32> gprs{};
using MemoryContext = std::remove_cvref_t<decltype(memory_out.prequest.pbits.pmemory.pcontext)>;
struct Response { std::uint64_t first; unsigned second; MemoryContext context; };
std::deque<Response> responses;
unsigned cycle = 0, stores = 0, requests = 0, lookups = 0, triples = 0, paired_returns = 0;
std::uint64_t pc = 0x8000, fault_pc = 0, redirect_pc = 0, redirect_target = 0;
unsigned fault_disposition = 1;
auto &resolution(unsigned lane) {
  if (lane == 0) return resolution_0_in;
  if (lane == 1) return resolution_1_in;
  return resolution_2_in;
}
const auto &memory_stage(unsigned lane) {
  if (lane == 0) return memory_stage_0_out;
  if (lane == 1) return memory_stage_1_out;
  return memory_stage_2_out;
}
const auto &retired(unsigned lane) {
  if (lane == 0) return retired_0_out;
  if (lane == 1) return retired_1_out;
  return retired_2_out;
}
template <class T> void store(const T &r) {
  auto &word = words[r.paddress & ~UINT64_C(7)];
  for (unsigned byte = 0; byte < 8; ++byte)
    if (r.pbyte_umask & (1u << byte)) {
      const auto mask = UINT64_C(255) << (8 * byte);
      word = (word & ~mask) | (r.pdata & mask);
    }
  ++stores;
}
void step() {
  pipeline_in.presponse.pvalid = lookup_valid;
  pipeline_in.presponse.pbits.poutcome = replay_lookup ? 3 : slow ? 0 : lookup.paccess == 1 ? 1 : 2;
  pipeline_in.presponse.pbits.pdata = words[lookup.paddress & ~UINT64_C(7)];
  pipeline_in.pcommit_uready = accepting;
  memory_in.prequest.pready = accepting;
  memory_in.pdrained = responses.empty();
  memory_in.presponse.pvalid = !responses.empty() && responses.front().second <= cycle;
  memory_in.presponse.pbits.pdata = responses.empty() ? 0 : responses.front().first;
  memory_in.presponse.pbits.pcontext = responses.empty() ? MemoryContext{} : responses.front().context;
  split_in.prequest.pready = !split_active;
  split_in.presponse.pvalid = split_active && cycle >= split_due;
  split_in.presponse.pbits = split_reply;
  vector_precheck_in.prequest.pready = !proof;
  vector_precheck_in.presponse.pvalid = proof;
  vector_precheck_in.presponse.pbits = 1;
  for (unsigned lane = 0; lane < 3; ++lane) resolution(lane) = {};
  vector_fast_in.presponse.pvalid = 0;
  eval();
  if (certify_store && vector_fast_out.prequest.pvalid) {
    const auto &span = vector_fast_out.prequest.pbits;
    CHECK(span.pstore && span.pfirst == 0x100 && span.plast == 0x107);
    vector_fast_in.presponse.pvalid = 1;
    vector_fast_in.presponse.pbits.prange = span;
    vector_fast_in.presponse.pbits.pppn = vector_fast_in.presponse.pbits.plast_uppn = 1;
  }
  for (unsigned lane = 0; lane < 3; ++lane)
    if (fault_pc && memory_stage(lane).pvalid && memory_stage(lane).pbits.ppc == fault_pc) {
      resolution(lane).pvalid = 1;
      resolution(lane).pbits.pdisposition = fault_disposition;
      resolution(lane).pbits.pcause = 13;
      resolution(lane).pbits.pvalue = 0x1234;
    }
  eval();
  if (!reset) {
    for (unsigned lane = 0; lane < 3; ++lane)
      if (memory_stage(lane).pvalid) mem_cycle[memory_stage(lane).pbits.ppc] = cycle;
    triples += issued == 3;
    lookups += pipeline_out.prequest.pvalid;
    unsigned count = 0;
    for (unsigned lane = 0; lane < 3; ++lane) if (retired(lane).pvalid) {
      const auto &r = retired(lane).pbits;
      CHECK(!lanes.contains(r.pfetched.ppc));
      CHECK(r.pfetched.praw_uinstruction == original_instructions.at(r.pfetched.ppc));
      lanes[r.pfetched.ppc] = lane;
      values[r.pfetched.ppc] = r.pdata;
      if (r.pwrite && !r.pdeferred) gprs[r.prd] = r.pdata;
      ++count;
    }
    CHECK(count == retired_count);
    if (completed_out.pvalid && completed_out.pbits.pwrite)
      gprs[completed_out.pbits.prd] = completed_out.pbits.pdata;
    if (completed_out.pvalid && completed_out.pbits.pwrite &&
        retired(0).pvalid && retired(0).pbits.pwrite && !retired(0).pbits.pdeferred &&
        retired(1).pvalid && retired(1).pbits.pwrite && !retired(1).pbits.pdeferred) {
      CHECK(!retired(2).pvalid);
      ++paired_returns;
    }
    if (redirect_out.pvalid) {
      redirect_pc = redirect_out.pbits.ppc;
      redirect_target = redirect_out.pbits.ptarget;
    }
    if (branch_update_out.pvalid) {
      const auto &update = branch_update_out.pbits;
      const bool compressed = (original_instructions.at(update.ppc) & 3) != 3;
      CHECK(update.pbranch && update.pcompressed == compressed);
      CHECK(update.preturn_uaddress == update.ppc + (compressed ? 2 : 4));
      ++training[update.ppc];
      training_cycle[update.ppc] = cycle;
    }
    if (pipeline_out.pcommit && accepting) store(commit_owner);
    if (memory_in.presponse.pvalid && memory_out.presponse.pready) responses.pop_front();
    if (memory_out.prequest.pvalid && accepting) {
      ++requests;
      const auto &r = memory_out.prequest.pbits.pmemory;
      if (r.paccess == 2) store(r);
      responses.push_back({words[r.paddress & ~UINT64_C(7)], cycle + 8, r.pcontext});
    }
    if (split_in.presponse.pvalid) split_active = false;
    if (split_out.prequest.pvalid && split_in.prequest.pready) {
      const auto &r = split_out.prequest.pbits;
      CHECK(r.paccess == 1);
      const unsigned bytes = 1u << r.pwidth;
      std::uint64_t data = 0;
      for (unsigned byte = 0; byte < bytes; ++byte) {
        const auto address = r.paddress + byte;
        data |= ((words[address & ~UINT64_C(7)] >> (8 * (address & 7))) & 255) << (8 * byte);
      }
      if (!r.punsigned && bytes < 8 && (data & (UINT64_C(1) << (8 * bytes - 1))))
        data |= UINT64_MAX << (8 * bytes);
      split_reply = {};
      split_reply.presponse.pdata = data;
      split_reply.ppage_ufault = split_fault;
      split_reply.pfault_uaddress = r.paddress;
      split_active = true;
      split_due = cycle + 12;
    }
  }
  const bool next_proof = (proof && !vector_precheck_out.presponse.pready) ||
      (vector_precheck_out.prequest.pvalid && vector_precheck_in.prequest.pready);
  commit_owner = lookup;
  lookup = pipeline_out.prequest.pbits.pmemory;
  lookup_valid = pipeline_out.prequest.pvalid;
  tick_model();
  proof = next_proof;
  ++cycle;
}
void drain(unsigned n = 80) { for (unsigned i = 0; i < n; ++i) step(); }
std::uint64_t send(std::initializer_list<std::uint32_t> instructions) {
  const auto base = pc;
  instructions_in = {};
  instructions_in.pvalid = 1;
  instructions_in.pbits.pcount = instructions.size();
  unsigned index = 0;
  for (auto instruction : instructions) {
    auto &entry = instructions_in.pbits.pentries[index++];
    entry.ppc = pc;
    entry.pinstruction = entry.praw_uinstruction = instruction;
    original_instructions[pc] = instruction;
    entry.psequential_upc = pc + 4;
    pc += 4;
  }
  for (unsigned wait = 0;; ++wait) {
    CHECK(wait < 200);
    eval();
    const bool accepted = instructions_out.pready;
    step();
    if (accepted) break;
  }
  instructions_in.pvalid = 0;
  return base;
}
std::uint64_t third(std::uint32_t instruction) { return send({0x13, 0x13, instruction}) + 8; }
std::uint32_t addi(unsigned rd, unsigned rs, int imm) {
  return (std::uint32_t(imm & 4095) << 20) | rs << 15 | rd << 7 | 0x13;
}
std::uint32_t fp(unsigned fn, unsigned rd, unsigned rs1, unsigned rs2) {
  return fn << 25 | rs2 << 20 | rs1 << 15 | rd << 7 | 0x53;
}
std::uint32_t vi(unsigned fn, unsigned vs2, unsigned vs1, unsigned kind, unsigned vd) {
  return fn << 26 | 1u << 25 | vs2 << 20 | vs1 << 15 | kind << 12 | vd << 7 | 0x57;
}
int main() {
  return run_test([] {
    reset = 1; step(); step(); reset = 0;
    send({0x60b7}); drain(); // x1=0x6000
    send({addi(1, 1, 0x600)}); drain();
    send({0x30009073}); drain(); // FS/VS enabled
    send({addi(1, 0, 0x100), addi(2, 0, 42)}); drain();
    const auto st = third(0x0020b023); drain(); // sd x2,0(x1)
    CHECK(lanes.at(st) == 2 && words[0x100] == 42);
    const auto ld = third(0x0000b183); drain();
    CHECK(lanes.at(ld) == 2 && gprs[3] == 42);
    // CoreMark's li / bge / load group needs the alternate rs1 donor.
    send({addi(15, 0, 0x100), addi(21, 0, 42)}); drain();
    const auto borrowed = send({addi(18, 0, 0), (21u << 20) | (18u << 15) | 0x5063, (15u << 15) | (15u << 7) | 0x3003});
    drain();
    CHECK(lanes.at(borrowed) == 0 && lanes.at(borrowed + 4) == 1 && lanes.at(borrowed + 8) == 2);
    CHECK(gprs[15] == 42);
    // Expanded C.MV / C.J / ADDW executes as three lanes, retaining raw parcels.
    send({addi(13, 0, 123), addi(14, 0, 7), addi(17, 0, 9)}); drain();
    const auto move_group = pc;
    instructions_in = {};
    instructions_in.pvalid = 1;
    instructions_in.pbits.pcount = 3;
    const std::array<std::uint32_t, 3> expanded{(13u << 20) | (12u << 7) | 0x33, 0x0040006f, (17u << 20) | (14u << 15) | (13u << 7) | 0x3b};
    const std::array<std::uint32_t, 3> raw{0x8636, 0xa011, expanded[2]};
    for (unsigned lane = 0; lane < 3; ++lane) {
      auto &entry = instructions_in.pbits.pentries[lane];
      entry.ppc = pc;
      entry.pinstruction = expanded[lane];
      entry.praw_uinstruction = original_instructions[pc] = raw[lane];
      entry.psequential_upc = pc + (lane < 2 ? 2 : 4);
      if (lane == 1) { entry.pprediction.pvalid = 1; entry.pprediction.ppc = pc; entry.pprediction.ptarget = pc + 4; }
      pc = lane == 1 ? pc + 4 : entry.psequential_upc;
    }
    for (unsigned wait = 0;; ++wait) {
      CHECK(wait < 200); eval(); const bool accepted = instructions_out.pready; step();
      if (accepted) break;
    }
    instructions_in.pvalid = 0; drain();
    CHECK(lanes.at(move_group) == 0 && lanes.at(move_group + 2) == 1 && lanes.at(move_group + 6) == 2);
    CHECK(gprs[12] == 123 && gprs[13] == 16);
    slow = true;
    const auto miss = third(0x0000b203); drain();
    CHECK(lanes.at(miss) == 2 && gprs[4] == 42 && requests == 1);
    accepting = false;
    const auto retry = third(0x0000b283); drain();
    CHECK(!lanes.contains(retry) && redirect_pc == retry);
    accepting = true;
    pc = retry; send({0x0000b283}); drain(); CHECK(gprs[5] == 42);
    slow = false;
    // An older second-lane fault/replay suppresses third-lane stores.
    for (auto disposition : {1u, 2u}) {
      const auto before = stores;
      fault_pc = pc + 4; fault_disposition = disposition;
      const auto base = send({addi(6, 0, 9), addi(0, 0, 0), 0x0020b023}); drain();
      CHECK(lanes.contains(base) && !lanes.contains(base + 4) && !lanes.contains(base + 8));
      CHECK(stores == before && redirect_pc == base + 4);
      fault_pc = 0;
    }
    // Lane-three correction retires its older prefix and trains its branch.
    const auto branch = third(0x00000863); drain(); // beq x0,x0,+16
    CHECK(lanes.at(branch) == 2 && redirect_pc == branch && redirect_target == branch + 16);
    CHECK(training.at(branch) == 1);
    // Both operands are 42. The last lane must compare its own nonzero rs1,
    // not its target or stale data in the shared completion slot.
    const auto not_taken = third(0x01511863); drain(); // bne x2,x21,+16
    CHECK(lanes.at(not_taken) == 2 && redirect_pc == branch && training.at(not_taken) == 1);
    const auto jump = third(0x010000ef); drain(); // jal x1,+16
    CHECK(lanes.at(jump) == 2 && gprs[1] == jump + 4 && redirect_target == jump + 16);
    const auto indirect = third(0x000082e7); drain(); // jalr x5,0(x1)
    CHECK(lanes.at(indirect) == 2 && gprs[5] == indirect + 4 && redirect_target == jump + 4);
    send({addi(1, 0, 0x100)}); drain();
    const auto old_stores = stores;
    const auto killed_store = send({0x13, 0x00000863, 0x0020b023}); drain();
    CHECK(lanes.contains(killed_store + 4) && !lanes.contains(killed_store + 8));
    CHECK(stores == old_stores);
    // Three retiring branches bypass the first update and fill both FIFO entries.
    // The queued tail is at the top of each canonical half: its full return
    // address crosses the positive Sv39 boundary or wraps through XLEN zero.
    const auto resume_pc = pc;
    for (auto base : {UINT64_C(0x0000003ffffffff6), UINT64_C(0xfffffffffffffff6)}) {
      pc = base;
      send({0x00001463, 0x00001463, 0x00001463}); drain();
      for (unsigned i = 0; i < 3; ++i) {
        const auto source = base + 4*i;
        CHECK(lanes.at(source) == i && training.at(source) == 1);
        CHECK(training_cycle.at(source) == training_cycle.at(base) + i);
      }
    }
    pc = resume_pc;
    // FP fixed, variable, and late-GPR returns retain lane-three ownership.
    const auto cvt = third(fp(0x69, 1, 2, 0)); drain(); CHECK(lanes.at(cvt) == 2);
    const auto sum = third(fp(1, 2, 1, 1)); drain(); CHECK(lanes.at(sum) == 2);
    const auto toint = third(fp(0x61, 7, 2, 0)); drain(); CHECK(lanes.at(toint) == 2 && gprs[7] == 84);
    const auto div = third(fp(13, 3, 2, 1)); drain(); CHECK(lanes.at(div) == 2);
    third(fp(0x61, 8, 3, 0)); drain(); CHECK(gprs[8] == 2);
    words[0x100] = UINT64_C(0x4008000000000000);
    const auto fld = third(0x0000b207); drain(); CHECK(lanes.at(fld) == 2);
    const auto moved = third(fp(0x71, 16, 4, 0)); drain();
    CHECK(lanes.at(moved) == 2 && gprs[16] == words[0x100]);
    const auto fsd = third(0x0040b427); drain();
    CHECK(lanes.at(fsd) == 2 && words[0x108] == words[0x100]);
    const auto mul = third(0x022105b3); drain(); CHECK(lanes.at(mul) == 2 && gprs[11] == 1764);
    const auto idiv = third(0x0225c633); drain(); CHECK(lanes.at(idiv) == 2 && gprs[12] == 42);
    // A launched FP operation cannot update its FPR after an older peer faults.
    fault_pc = pc + 4; fault_disposition = 1;
    const auto killed = third(fp(1, 3, 1, 1)); drain();
    CHECK(!lanes.contains(killed)); fault_pc = 0;
    third(fp(0x61, 8, 3, 0)); drain(); CHECK(gprs[8] == 2);
    // Slot one takes a register vtype while slot two takes its FP divisor.
    send({addi(14, 0, 8)}); drain();
    const auto vsetvl = 0x80007057u | (14u << 20) | (2u << 15) | (6u << 7);
    const auto mixed = send({0x13, vsetvl, fp(13, 5, 2, 1)}); drain();
    CHECK(lanes.at(mixed + 4) == 1 && lanes.at(mixed + 8) == 2);
    send({0xc21023f3}); drain(); // csrr x7,vtype
    third(fp(0x61, 18, 5, 0)); drain();
    CHECK(gprs[7] == 8 && gprs[18] == 2);

    // Lane three captures f1=42.0, then the next group captures f2=84.0.
    // The scalar reader of f3=2.0 must wait for the vector FPR owner.
    send({0xc0007057 | (3u << 23) | (1u << 15)}); drain(); // e64,m1,vl=1
    const auto first_splat = third(vi(23, 0, 1, 5, 8));
    const auto next_splat = send({vi(23, 0, 2, 5, 9), fp(0x61, 19, 3, 0)});
    drain();
    CHECK(lanes.at(first_splat) == 2 && lanes.at(next_splat) == 0);
    CHECK(lanes.at(next_splat + 4) == 0 && gprs[19] == 2);
    const auto before_kill = triples;
    const auto killed_splat = send({0x13, 0x00000863, vi(23, 0, 3, 5, 8)});
    drain();
    CHECK(triples == before_kill + 1 && !lanes.contains(killed_splat + 8));
    CHECK(redirect_pc == killed_splat + 4 && redirect_target == killed_splat + 20);
    pc = redirect_target;
    third(vi(16, 8, 0, 2, 19)); drain();
    CHECK(gprs[19] == UINT64_C(0x4045000000000000));
    third(vi(16, 9, 0, 2, 19)); drain();
    CHECK(gprs[19] == UINT64_C(0x4055000000000000));

    // A vector-vector add leaves all FPR read ports to the lane-three FMA.
    // The lane carries f4 and f3, while the group retains f1 as the addend.
    const auto fused = (1u << 27) | (1u << 25) | (3u << 20) | (4u << 15) | (6u << 7) | 0x43u;
    const auto fp_group = send({0x13, vi(0, 8, 9, 1, 10), fused}); drain(160);
    CHECK(lanes.at(fp_group + 4) == 1 && lanes.at(fp_group + 8) == 2);
    third(vi(16, 10, 0, 2, 19)); drain();
    CHECK(gprs[19] == UINT64_C(0x405f800000000000)); // 42 + 84
    third(fp(0x61, 19, 6, 0)); drain();
    CHECK(gprs[19] == 48); // 3 * 2 + 42

    // Third-lane vector configuration and arithmetic use the same sequencer.
    const auto config = third(0xc0007057 | 4u << 15 | 6u << 7); drain();
    CHECK(lanes.at(config) == 2 && gprs[6] == 4);
    const auto move = third(vi(23, 0, 11, 3, 1)); drain(); CHECK(lanes.at(move) == 2);
    // A middle-lane branch kills the vector owner. Its write must not reach v1.
    const auto before_skip = triples;
    const auto skipped = send({0x13, 0x00000863, vi(23, 0, 5, 3, 1)}); drain();
    CHECK(triples == before_skip + 1);
    CHECK(lanes.at(skipped + 4) == 1 && !lanes.contains(skipped + 8));
    CHECK(redirect_pc == skipped + 4 && redirect_target == skipped + 20);
    pc = redirect_target;
    const auto read = third(vi(16, 1, 0, 2, 9)); drain(); CHECK(lanes.at(read) == 2 && gprs[9] == 11);
    // Distinct base and negative stride must survive a lane-three rejection.
    // Reissue in lane zero after the older scalar prefix has retired.
    send({addi(14, 0, -8)}); drain();
    const auto strided = 0x0a000027u | (14u << 20) | (1u << 15) | (1u << 7); // vsse8.v v1,(x1),x14
    const auto before_stride = stores;
    fault_pc = pc + 8; fault_disposition = 2;
    const auto rejected_store = third(strided); drain();
    CHECK(redirect_target == rejected_store && !lanes.contains(rejected_store));
    CHECK(lanes.at(rejected_store - 4) == 1 && stores == before_stride);
    pc = redirect_target; fault_pc = 0; fault_disposition = 1;
    send({strided}); drain(160);
    CHECK(lanes.contains(rejected_store) && stores == before_stride + 4);
    for (unsigned i = 0; i < 4; ++i) CHECK((words[0x100 - i * 8] & 0xff) == 11);

    // Retained vector memory may normalize retirement, but must preserve both older scalars.
    words[0x100] = 0x04030201;
    const auto load = third(0x02008087); drain(160); // vle8.v v1,(x1)
    CHECK(lanes.contains(load) && lanes.contains(load - 4) && lanes.contains(load - 8));
    third(vi(16, 1, 0, 2, 10)); drain(); CHECK(gprs[10] == 1);
    const auto vs = third(0x020080a7); drain(160); // vse8.v v1,(x1)
    CHECK(lanes.contains(vs) && (words[0x100] & 0xffffffff) == 0x04030201);
    // An uncertified vector load in lane two retains only itself, not lane one's retirement.
    const auto retained = send({addi(13, 0, 73), 0x02008107, addi(14, 0, 91)});
    drain(160);
    CHECK(lanes.contains(retained) && lanes.contains(retained + 4));
    CHECK(!lanes.contains(retained + 8) && redirect_target == retained + 8);
    pc = retained + 8; send({addi(14, 0, 91)}); drain(); CHECK(gprs[14] == 91);
    // A middle-lane vset forwards its new geometry to the third-lane descriptor.
    const auto configured = send({0x13, 0xc0007057 | 2u << 15, vi(23, 0, 7, 3, 2)});
    drain(); CHECK(lanes.at(configured + 8) == 2);
    third(vi(16, 2, 0, 2, 15)); drain(); CHECK(gprs[15] == 7);
    // Switching e8 -> e16 must preserve x1's high byte in the lane-two splat.
    // Change from compute to a translated store to compute on adjacent edges.
    // Only the store owns the proof; it must see v3 before the in-place add.
    certify_store = true;
    vector_fast_in.pcandidate_ucurrent = 1;
    const auto wide = send({addi(16, 0, 91), 0xc0007057 | (1u << 23) | (2u << 15), vi(23, 0, 1, 4, 3)});
    const auto store = send({0x13, 0x0200d1a7}); // vse16.v v3,(x1)
    const auto vector_sum = send({vi(0, 3, 3, 3, 3), addi(17, 0, 92), 0x13});
    drain();
    certify_store = false;
    vector_fast_in.pcandidate_ucurrent = 0;
    CHECK(mem_cycle.at(store + 4) == mem_cycle.at(wide + 8) + 1);
    CHECK(mem_cycle.at(vector_sum) == mem_cycle.at(store + 4) + 1);
    CHECK(lanes.at(store + 4) == 1 && words[0x1100] == 0x01000100);
    CHECK(lanes.at(wide + 4) == 1 && lanes.at(wide + 8) == 2 && gprs[16] == 91);
    CHECK(lanes.at(vector_sum) == 0 && lanes.at(vector_sum + 4) == 1 && gprs[17] == 92);
    third(vi(16, 3, 0, 2, 15)); drain(); CHECK(gprs[15] == 0x103);

    // Replay an in-place add in lane zero after lane two was rejected. The
    // younger splat must neither replace the rejected decode nor modify v3.
    const auto increment = vi(0, 3, 1, 3, 3);
    const auto before_replay = triples;
    fault_pc = pc + 8; fault_disposition = 2;
    const auto rejected = send({0x13, addi(16, 0, 93), increment});
    const auto wrong_path = send({vi(23, 0, 9, 3, 3)});
    drain();
    CHECK(triples == before_replay + 1 && lanes.at(rejected + 4) == 1 && gprs[16] == 93);
    CHECK(redirect_pc == fault_pc && redirect_target == fault_pc);
    CHECK(!lanes.contains(fault_pc) && !lanes.contains(wrong_path));
    pc = redirect_target; fault_pc = 0; fault_disposition = 1;
    const auto retried = send({increment, 0xc0007057 | (2u << 15), 0x13});
    drain();
    CHECK(lanes.at(retried) == 0 && lanes.at(retried + 4) == 1);
    third(vi(16, 3, 0, 2, 15)); drain(); CHECK(gprs[15] == 4);
    // Three-wide address forwarding and same-rd priority must agree with real RF
    // contents, not just retirement data. Preserve the older value when the
    // younger load does not write at this WB boundary.
    for (unsigned destination : {13u, 14u}) for (unsigned mode = 0; mode < 8; ++mode) {
      const bool split = mode >= 6, success = mode < 2 || mode == 6;
      const auto address = split ? 0x111u : 0x110u;
      send({addi(14, 0, 0x777), addi(15, 0, 4), addi(19, 0, split ? 0x101 : 0x100)}); drain();
      words[0x110] = split ? UINT64_C(0xffffff8000002a00) : UINT64_C(0xffffffff8000002a);
      slow = mode == 1 || mode == 2;
      accepting = mode != 2;
      split_fault = mode == 7;
      if (mode >= 3 && mode < 6) {
        fault_pc = pc + (mode == 5 ? 4 : 8);
        fault_disposition = mode == 4 ? 2 : 1;
      }
      const auto before = triples;
      const auto before_requests = requests;
      const auto base = send({addi(13, 14, 0), (19u << 20) | (15u << 15) | (4u << 12) | (14u << 7) | 0x2000003b,
                              (14u << 15) | (destination << 7) | 0x2003}); // SH2ADD.UW then LW.
      drain();
      CHECK(triples == before + 1 && lanes.at(base) == 0);
      CHECK(values.at(base) == 0x777);
      if (mode == 5) CHECK(!lanes.contains(base + 4));
      else CHECK(lanes.at(base + 4) == 1 && values.at(base + 4) == address);
      if (success) CHECK(lanes.at(base + 8) == (split ? 0 : 2));
      else CHECK(!lanes.contains(base + 8) && redirect_pc == base + (mode == 5 ? 4 : 8));
      CHECK(requests == before_requests + (mode == 1 ? 1 : 0));
      const auto want13 = success && destination == 13 ? UINT64_C(0xffffffff8000002a) : 0x777;
      const auto want14 = success && destination == 14 ? UINT64_C(0xffffffff8000002a) : mode == 5 ? 0x777 : address;
      slow = false; accepting = true; fault_pc = 0;
      send({addi(20, 13, 0), addi(21, 14, 0)}); drain();
      CHECK(gprs[20] == want13 && gprs[21] == want14);
      if (mode == 2 || mode == 4) {
        // Replay only the load suffix, with its older address producer in the RF.
        const auto next = pc; pc = base + 8;
        send({(14u << 15) | (destination << 7) | 0x2003}); drain(); pc = next;
        send({addi(22, destination, 0)}); drain();
        CHECK(gprs[22] == UINT64_C(0xffffffff8000002a));
      }
    }
    // A zero-offset store uses the adjacent address but retains its own data.
    send({addi(14, 0, 9), addi(15, 0, 4), addi(19, 0, 0x100)}); drain();
    send({addi(12, 0, 73)}); drain();
    const auto address_store = send({addi(13, 14, 0), (19u << 20) | (15u << 15) | (4u << 12) | (14u << 7) | 0x2000003b,
                                     (12u << 20) | (14u << 15) | 0x2023});
    drain(); CHECK(lanes.at(address_store + 8) == 2 && (words[0x110] & 0xffffffff) == 73);
    // A middle-lane miss preserves the first write while the third fixed port
    // writes independently. A hit instead suppresses only the older same-rd write.
    for (bool delayed : {false, true}) {
      send({addi(10, 0, 0x110)}); drain();
      words[0x110] = 91; slow = delayed;
      const auto before = triples;
      const auto middle = send({addi(13, 0, 17), (10u << 15) | (13u << 7) | 0x2003, addi(14, 0, 19)});
      drain(); slow = false;
      CHECK(triples == before + 1 && lanes.at(middle) == 0 && lanes.at(middle + 4) == 1);
      CHECK(lanes.at(middle + 8) == 2 && values.at(middle) == 17);
      send({addi(20, 13, 0), addi(21, 14, 0)}); drain();
      CHECK(gprs[20] == 91 && gprs[21] == 19);
    }
    // Each service return uses the last port while two older writers proceed.
    constexpr auto returned_word = UINT64_C(0xfedcba9876543210);
    struct ReturnCase {
      std::uint32_t operation;
      std::uint64_t expected;
      unsigned groups;
      bool delayed_load;
    };
    const ReturnCase returns[] = {
      {(10u << 15) | (17u << 7) | 0x3003, returned_word, 32, true}, // LD x17,0(x10)
      {0x022108b3u, 1764, 32, false}, // MUL x17,x2,x2
      {fp(0x61, 17, 2, 0), 84, 32, false},
      {vi(16, 2, 0, 2, 17), 7, 32, false},
      {0x022548b3u, 6, 96, false}, // DIV x17,x10,x2
    };
    for (const auto &[operation, expected, groups, delayed_load] : returns) {
      send({addi(10, 0, 0x110), addi(2, 0, 42)}); drain();
      words[0x110] = returned_word;
      const auto before_returns = paired_returns;
      slow = delayed_load;
      third(operation);
      for (unsigned group = 0; group < groups; ++group)
        send({addi(20, 0, group), addi(21, 0, group + 1), addi(22, 0, group + 2)});
      drain(); slow = false;
      if (paired_returns == before_returns)
        std::cerr << "no paired return for instruction " << operation << " at cycle " << cycle << '\n';
      CHECK(paired_returns > before_returns);
      send({addi(23, 20, 0), addi(24, 21, 0), addi(25, 22, 0)}); drain();
      CHECK(gprs[23] == groups - 1 && gprs[24] == groups && gprs[25] == groups + 1);
      send({addi(26, 17, 0)}); drain();
      CHECK(gprs[26] == expected);
    }
    CHECK(triples >= 15);

    // The branch reaches MEM in the load's WB cycle. Use a stale nonmatching
    // register and a signed upper-word hit to check both comparator inputs.
    send({addi(1, 0, 0x100), addi(2, 0, -2)}); drain();
    words[0x100] = UINT64_C(0xfffffffe00000007);
    constexpr unsigned lw = 0x0040a183; // lw x3,4(x1)
    // The late ALU uses the sign-extended WB value, including when its
    // other input comes from the immediately preceding slot in MEM.
    const auto hit = send({lw, addi(6, 3, 7), addi(7, 6, 1)}); drain();
    CHECK(mem_cycle.at(hit + 4) == mem_cycle.at(hit) + 1);
    CHECK(mem_cycle.at(hit + 8) == mem_cycle.at(hit) + 2);
    CHECK(values.at(hit + 4) == 5 && values.at(hit + 8) == 6);
    // A fixed WB slot is not a deferred WAW hazard. Three successive late
    // operations can read and update the same destination without bubbles.
    const auto inplace = send({addi(5, 2, 4), addi(5, 5, 5), addi(5, 5, -1)});
    send({addi(5, 5, 3)}); drain();
    CHECK(lanes.at(inplace + 4) == 1 && values.at(inplace + 4) == 7);
    CHECK(mem_cycle.at(inplace + 8) == mem_cycle.at(inplace) + 1);
    CHECK(mem_cycle.at(inplace + 12) == mem_cycle.at(inplace) + 2);
    CHECK(values.at(inplace + 8) == 6 && values.at(inplace + 12) == 9);
    // Back-to-back load, late ALU, branch. The branch sees x6 from WB
    // before RR could have captured it, and must squash its younger peer.
    const auto chain = send({lw, addi(6, 3, 2), 0x00030863}); // beq x6,x0,+16
    send({addi(7, 0, 99)}); drain();
    CHECK(mem_cycle.at(chain + 4) == mem_cycle.at(chain) + 1);
    CHECK(mem_cycle.at(chain + 8) == mem_cycle.at(chain) + 2);
    CHECK(redirect_pc == chain + 8 && redirect_target == chain + 24);
    CHECK(training.at(chain + 8) == 1 && !lanes.contains(chain + 12));

    // The preceding group produces x6 in the shared ALU and x3 in the
    // load path. Both the ALU and comparator consume both WB lanes.
    const auto writers = send({addi(5, 2, 4), addi(6, 5, 5), lw});
    const auto readers = send({0x006183b3, 0x00619863, addi(8, 0, 1)}); drain();
    CHECK(lanes.at(writers + 4) == 1 && lanes.at(writers + 8) == 2);
    CHECK(mem_cycle.at(readers) == mem_cycle.at(writers) + 1);
    CHECK(mem_cycle.at(readers + 4) == mem_cycle.at(readers));
    CHECK(values.at(readers) == 5 && redirect_pc == readers + 4);
    CHECK(!lanes.contains(readers + 8));

    // A nearer ordinary EX writer shadows a late result to the same rd.
    const auto overwrite = send({addi(5, 2, 4), addi(6, 5, 5), addi(6, 0, 20)});
    const auto use = send({addi(7, 6, 1)}); drain();
    CHECK(lanes.at(overwrite + 8) == 2 && values.at(use) == 21);
    send({addi(3, 0, 99)}); drain();
    const auto prior_load = third(lw);
    const auto mixed_add = send({addi(5, 2, 11), 0x00328333, addi(7, 0, 1)}); drain(); // add x6,x5,x3
    CHECK(mem_cycle.at(mixed_add + 4) == mem_cycle.at(prior_load) + 1);
    CHECK(lanes.at(mixed_add + 4) == 1 && values.at(mixed_add + 4) == 7);
    // Exercise late word shifts, signed comparisons and logic with two
    // registered sources, including a younger overwrite of the first source.
    const auto shift = send({addi(5, 2, -7), 0x4012d31b}); drain(); // sraiw x6,x5,1
    CHECK(lanes.at(shift + 4) == 1 && values.at(shift + 4) == UINT64_MAX - 4);
    const auto less = send({addi(5, 2, -1), 0x0022a333}); drain(); // slt x6,x5,x2
    CHECK(lanes.at(less + 4) == 1 && values.at(less + 4) == 1);
    const auto logic = send({addi(5, 2, 6), addi(6, 2, 3), 0x0062e2b3}); drain(); // or x5,x5,x6
    CHECK(lanes.at(logic + 8) == 2 && values.at(logic + 8) == 5);
    constexpr unsigned beq = (2u << 20) | (3u << 15) | 0x863;
    constexpr unsigned bne = (3u << 20) | (2u << 15) | 0x1863;
    for (auto compare : {beq, bne}) {
      send({addi(3, 0, 99)}); drain();
      const auto base = send({lw, compare, addi(4, 0, 1)}); drain();
      CHECK(mem_cycle.at(base + 4) == mem_cycle.at(base) + 1);
      CHECK(training.at(base + 4) == 1 && lanes.contains(base + 4));
      CHECK(lanes.contains(base + 8) == (compare == bne));
      if (compare == beq) CHECK(redirect_pc == base + 4 && redirect_target == base + 20);
    }

    // One comparison uses both bypasses: lane 3's load from the preceding
    // group and lane 1's ADD in the branch's own group.
    send({addi(2, 0, 0), addi(3, 0, 99), addi(5, 0, -1)}); drain();
    const auto producer = third(lw);
    const auto pair = send({0x00528133, bne, addi(4, 0, 1)}); drain(); // add x2,x5,x5
    CHECK(lanes.at(producer) == 2 && lanes.at(pair + 4) == 1);
    CHECK(mem_cycle.at(pair + 4) == mem_cycle.at(producer) + 1);
    CHECK(training.at(pair + 4) == 1 && lanes.contains(pair + 8));

    // A slow accepted load retires and replays its first consumer. A rejected
    // lookup replays the load itself. Neither attempt may commit the next
    // dependent ALU operation or train a dependent branch.
    constexpr unsigned load_x3 = 0x0000b183; // ld x3,0(x1)
    words[0x100] = UINT64_MAX - 1;
    for (bool replay : {false, true}) {
      send({addi(3, 0, 99), addi(6, 0, 12)}); drain();
      const auto before = requests;
      slow = !replay; replay_lookup = replay;
      const auto base = send({load_x3, addi(6, 3, 5), addi(7, 6, 1)});
      for (unsigned wait = 0; redirect_pc < base && wait < 20; ++wait) step();
      slow = replay_lookup = false;
      CHECK(mem_cycle.at(base + 4) == mem_cycle.at(base) + 1);
      CHECK(lanes.contains(base) == !replay && requests == before + !replay);
      CHECK(!lanes.contains(base + 4) && !lanes.contains(base + 8) && gprs[6] == 12);
      CHECK(redirect_pc == base + (replay ? 0 : 4) && redirect_target == redirect_pc);
      pc = redirect_target;
      if (replay) send({load_x3, addi(6, 3, 5), addi(7, 6, 1)});
      else send({addi(6, 3, 5), addi(7, 6, 1)});
      drain();
      CHECK(values.at(base + 4) == 3 && values.at(base + 8) == 4);
    }
    for (bool replay : {false, true}) {
      send({addi(3, 0, 99)}); drain();
      const auto before = requests;
      slow = !replay; replay_lookup = replay;
      const auto base = send({load_x3, bne, addi(4, 0, 1)});
      for (unsigned wait = 0; redirect_pc < base && wait < 20; ++wait) step();
      slow = replay_lookup = false;
      CHECK(mem_cycle.at(base + 4) == mem_cycle.at(base) + 1);
      CHECK(lanes.contains(base) == !replay && requests == before + !replay);
      CHECK(!training.contains(base + 4) && !lanes.contains(base + 4) && !lanes.contains(base + 8));
      CHECK(redirect_pc == base + (replay ? 0 : 4) && redirect_target == redirect_pc);
      pc = redirect_target;
      if (replay) send({load_x3, bne, addi(4, 0, 1)});
      else {
        CHECK(!responses.empty());
        send({bne, addi(4, 0, 1)});
      }
      drain();
      CHECK(training.at(base + 4) == 1 && lanes.contains(base + 8));
    }

    // x1=0x100 and x2=-2. The in-place add executes late and supplies
    // 0x103 directly to the following EX lookup, including for a store.
    constexpr unsigned add_base = 0x002282b3; // add x5,x5,x2
    constexpr unsigned read_byte = 0x0002c283; // lbu x5,0(x5)
    constexpr unsigned store_byte = 0x00228023; // sb x2,0(x5)
    for (auto access : {read_byte, store_byte}) {
      words[0x100] = UINT64_C(0x1234567889abcdef);
      const auto before = stores;
      const auto base = send({addi(5, 1, 5), add_base, access}); drain();
      CHECK(lanes.at(base + 4) == 1 && values.at(base + 4) == 0x103);
      CHECK(mem_cycle.at(base + 8) == mem_cycle.at(base + 4) + 1);
      if (access == read_byte) CHECK(values.at(base + 8) == 0x89);
      else CHECK(stores == before + 1 && words[0x100] == UINT64_C(0x12345678feabcdef));
    }

    // A speculative address cannot escape if the late ALU's load operand
    // misses. Only the original load probes; retry commits the store once.
    words[0x100] = 0x110;
    words[0x110] = 0;
    const auto before_lookups = lookups;
    const auto before_stores = stores;
    slow = true;
    const auto indirect_store = send({load_x3, addi(5, 3, 3), store_byte});
    for (unsigned wait = 0; redirect_pc < indirect_store && wait < 20; ++wait) step();
    slow = false;
    CHECK(redirect_target == indirect_store + 4 && lookups == before_lookups + 1);
    CHECK(stores == before_stores && !lanes.contains(indirect_store + 8));
    pc = redirect_target;
    send({addi(5, 3, 3), store_byte}); drain();
    CHECK(stores == before_stores + 1 && words[0x110] == UINT64_C(0xfe000000));

    // With an empty pipeline an interrupt must resume after the youngest retirement,
    // even when only the third instruction crossed into the next canonical page.
    send({0x30446073}); drain(); // csrsi mie,8 (MSIE)
    send({0x30046073}); drain(); // csrsi mstatus,8 (MIE)
    pc = UINT64_C(0xffffffff8000fff8);
    const auto group = send({addi(20, 0, 1), addi(21, 0, 2), addi(22, 0, 3)});
    drain();
    CHECK(lanes.at(group + 8) == 2);
    interrupts.pmachine_usoftware = 1; drain();
    CHECK(redirect_pc == group + 12);
    interrupts.pmachine_usoftware = 0;
  });
}
