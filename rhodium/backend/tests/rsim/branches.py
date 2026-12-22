# SPDX-License-Identifier: Apache-2.0
"""Check conditional execution counts, mux/effect semantics, and failed-edge retries."""
import os
import random
import re
import shlex


def stimuli():
    rng = random.Random(61006)
    rows, expected = [], []
    q = peer = carried = x = y = 0
    mask = (1 << 17) - 1
    cases = [(1, reset, enable, select, a, b)
             for reset in (0, 1) for enable in (0, 1) for select in range(4)
             for a, b in ((0, 0), (mask, 1), (mask, mask), (13, 21))]
    cases += [(rng.randrange(2), int(rng.randrange(9) == 0), rng.randrange(2),
               rng.randrange(4), rng.getrandbits(17), rng.getrandbits(17))
              for _ in range(500)]
    for tick, reset, enable, select, a, b in cases:
        shared = (a + b) & mask
        if tick:
            old_q = q
            if shared < b:
                carried = (~a) & mask
            if reset:
                q = peer = 0
                x, y = a, b
            elif enable:
                if select == 1:
                    product = a * b & mask
                    q = (product + (product >> 3) + old_q) & mask
                elif select == 2:
                    q = (~b) & mask
                peer = (~shared) & mask
                x, y = (old_q + a) & mask, (~b) & mask
        rows.append([tick, reset, enable, select, a, b])
        expected.append([q, peer, carried, x, y, shared])
    return '\n'.join(' '.join(f'{v:x}' for v in row) for row in rows) + '\n', expected


def driver(native):
    model = 'rsim_pRsimBranches::Model' if native else 'VRsimBranches'
    header = 'RsimBranches.hpp' if native else 'VRsimBranches.h'
    inputs = ['reset', 'enable', 'select', 'a', 'b']
    outputs = ['q', 'peer', 'carried', 'x', 'y', 'shared']
    def inp(name):
        return 'dut.inputs.p' + name if native else 'dut.' + name
    def out(name):
        return 'dut.outputs().p' + name if native else 'dut.' + name
    assignments = ' '.join(f'{inp(name)} = {name};' for name in inputs)
    observation = " << ' ' << ".join(out(name) for name in outputs)
    step = 'dut.tick();' if native else 'dut.clock = 0; dut.eval(); dut.clock = 1; dut.eval();'
    before = 'const auto before = rsim_branch_evaluations;' if native else 'dut.clock = 0; dut.eval();'
    count_check = '''if (rsim_branch_evaluations - before != unsigned(tick && !reset && enable && select == 1))
      throw std::logic_error("inactive register datapath executed");''' if native else ''
    retry = r'''
  // Failed attempts dirty the inactive bank; disabled retries must still hold.
  for (unsigned parity = 0; parity < 2; ++parity) {
    const auto old = dut.outputs().pq;
    dut.inputs.preset = 0; dut.inputs.penable = 1; dut.inputs.pselect = 1;
    dut.inputs.pa = 111; dut.inputs.pb = 333; dut.inputs.pallow = 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
      bool rejected = false;
      try { dut.tick(); } catch (const std::runtime_error&) { rejected = true; }
      if (!rejected || dut.outputs().pq != old) return 3;
      dut.eval();
      if (dut.outputs().pq != old) return 4;
    }
    dut.inputs.pallow = 1; dut.inputs.penable = 0; dut.tick();
    if (dut.outputs().pq != old) return 5;
    auto copied = dut;
    copied.inputs.penable = 1; copied.tick();
    if (copied.outputs().pq != ((111 * 333 + ((111 * 333) >> 3) + old) & 131071) || dut.outputs().pq != old) return 6;
  }
''' if native else ''
    return f'''// SPDX-License-Identifier: Apache-2.0
#include "{header}"
#include <iostream>
#include <stdexcept>
#include <cstdint>
{'unsigned rsim_branch_evaluations = 0;' if native else ''}
int main() {{
  {model} dut;
  {inp('allow')} = 1;
  std::uint64_t tick, reset, enable, select, a, b;
  std::cin >> std::hex; std::cout << std::hex;
  while (std::cin >> tick >> reset >> enable >> select >> a >> b) {{
    {before}
    {assignments}
    dut.eval(); dut.eval();
    if (tick) {{ {step} }}
    {count_check}
    std::cout << {observation} << '\\n';
  }}
{retry}
}}
'''


def run_suite(work, run, compare, differential):
    # Observe execution of the fixture's unique multiplication. This checks the
    # optimization itself, including inactive/reset/eval paths, without adding
    # diagnostics or counters to the production simulator interface.
    original = (work / 'RsimBranches.cpp').read_text()
    pattern = r'(?m)^(\s*\[\[maybe_unused\]\] const std::uint64_t v\d+ = [^\n]*v\d+ \* v\d+[^\n]*;)$'
    instrumented, count = re.subn(pattern, r'  ++rsim_branch_evaluations;\n\1', original)
    if count != 1:
        raise AssertionError(f'expected one capture multiplication, got {count}')
    source = work / 'branches-instrumented.cpp'
    source.write_text('extern unsigned rsim_branch_evaluations;\n' + instrumented)
    main = work / 'branches-main.cpp'
    main.write_text(driver(True))
    run(shlex.split(os.environ.get('CXX', 'c++')) +
        ['-std=c++17', '-O0', '-Wall', '-Wextra', '-Werror',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
         str(source), str(main), '-o', str(work / 'branches-native')], work, 'branches-build')
    stimulus, expected = stimuli()
    compare(run([str(work / 'branches-native')], work, 'branches-native', stimulus), expected, 'rsim branches')
    if differential:
        reference = work / 'branches-reference.cpp'
        reference.write_text(driver(False))
        run(['verilator', '--cc', '--exe', '--build', '--assert', '-j', '2',
             '--top-module', 'RsimBranches', '--Mdir', str(work / 'branches-obj'),
             str(work / 'RsimBranches.sv'), str(reference)], work, 'branches-verilator')
        compare(run([str(work / 'branches-obj/VRsimBranches')], work, 'branches-reference', stimulus), expected, 'SV branches')
    return len(expected)


def conditional_stimuli():
    rng = random.Random(61007)
    mask = (1 << 32) - 1
    rows, expected = [], []
    memory = [None] * 4
    captured = call_result = call_peer = group_a = group_b = 0
    read_result = (0, 0)
    # Initialize all words before probing synchronous old-state reads.
    cases = [(1, 0, 0, 1, 0, 0, 0, index, *([index + 10] * 9)) for index in range(4)]
    cases += [(tick, reset, select, we, re, ce, ae, 0, *([0xffffffff] * 9))
              for tick in (0, 1) for reset in (0, 1) for select in range(4)
              for we, re, ce, ae in ((0, 0, 0, 0), (1, 1, 1, 1), (1, 0, 1, 0), (0, 1, 0, 1))]
    cases += [(rng.randrange(2), int(rng.randrange(9) == 0), rng.randrange(4),
               *(rng.randrange(2) for _ in range(4)), rng.randrange(4),
               *(rng.getrandbits(32) for _ in range(9))) for _ in range(400)]
    for row in cases:
        tick, reset, select, we, re, ce, ae, index, *raw = row
        values = [(v * 3) & mask for v in raw]
        selected = values[0] if select == 1 else values[2] if select == 2 else values[1]
        if tick:
            captured = 17 if reset else (~selected & mask)
            group_a = 17 if reset else values[8]
            group_b = 19 if reset else (values[8] + 1) & mask
            if ce:
                argument = raw[4] if select == 1 else values[4]
                call_result = (2 * argument + 5) & mask
                call_peer = (2 * argument + 7) & mask
            read_result = memory[values[6] & 3] if re else None
            if read_result is None:
                read_result = (0, 0)
            if we:
                memory[index] = values[3]
        rows.append([*row, raw[4], values[5]])
        expected.append([(selected + values[2]) & mask, ~selected & mask, values[2],
                         captured, read_result, call_result, ~values[7] & mask if select == 1 else (values[7] + 1) & mask,
                         read_result, call_peer, group_a, group_b])
    return '\n'.join(' '.join(f'{v:x}' for v in row) for row in rows) + '\n', expected


CONDITIONAL_INPUTS = ['reset', 'select', 'write_enable', 'read_enable', 'call_enable', 'check_enable',
                      'index', 'comb_data', 'default_data', 'shared_data', 'write_data',
                      'call_data', 'check_data', 'read_index', 'sibling_data', 'group_data', 'raw_call', 'expected']
CONDITIONAL_PROBES = ['comb_data', 'default_data', 'shared_data', 'write_data', 'call_data', 'check_data', 'read_index', 'sibling_data', 'group_data']


def conditional_driver(native):
    def inp(name):
        return 'dut.inputs.p' + name.replace('_', '_u') if native else 'dut.' + name
    def out(name):
        return 'dut.outputs().p' + name.replace('_', '_u') if native else 'dut.' + name
    assignments = ' '.join(f'{inp(name)} = {name};' for name in CONDITIONAL_INPUTS)
    outputs = ['combined', 'inverted', 'shared', 'captured', 'read_data', 'call_result', 'sibling', 'read_peer', 'call_peer', 'group_a', 'group_b']
    observes = " << ' ' << ".join(out(name) for name in outputs)
    checks = '''
    const unsigned evals = 2 + 2 * unsigned(tick);
    const std::array<unsigned, 9> expected_counts = {evals * (select == 1), evals * (select != 1 && select != 2), evals,
      unsigned(tick && write_enable), unsigned(tick && call_enable && select != 1), unsigned(tick && check_enable && !reset),
      unsigned(tick && read_enable), evals, unsigned(tick && !reset)};
    if (rsim_conditional_evaluations != expected_counts) throw std::logic_error("conditional execution count");
    if (foreign_calls - calls_before != 2 * unsigned(tick && call_enable)) throw std::logic_error("DPI enable");
''' if native else ''
    if native and os.environ.get('RHODIUM_RSIM_TEST_CACHE'):
        # Cached pure mux owners may skip work; eager effects retain exact counts.
        checks = checks.replace('rsim_conditional_evaluations != expected_counts',
            '([&] { for (unsigned i = 0; i < 9; ++i) if ((i >= 3 && i <= 6) || i == 8 ? rsim_conditional_evaluations[i] != expected_counts[i] : rsim_conditional_evaluations[i] > expected_counts[i]) return true; return false; }())')
    retry = '''
  dut.inputs.preset = 0; dut.inputs.pcheck_uenable = 1;
  dut.inputs.pcheck_udata = 1; dut.inputs.pexpected = 0;
  dut.inputs.pwrite_uenable = 1; dut.inputs.pcall_uenable = 1;
  const auto before = dut.outputs().pcaptured;
  const auto calls_before = foreign_calls;
  bool rejected = false;
  try { dut.tick(); } catch (const std::runtime_error&) { rejected = true; }
  if (!rejected || dut.outputs().pcaptured != before || foreign_calls != calls_before) return 7;
  dut.inputs.pcheck_uenable = 0; dut.inputs.pwrite_uenable = 0; dut.inputs.pcall_uenable = 0;
  dut.tick();
  if (foreign_calls != calls_before) return 8;
''' if native else ''
    return f'''// SPDX-License-Identifier: Apache-2.0
#include "{'RsimConditionals.hpp' if native else 'VRsimConditionals.h'}"
#include <array>
#include <iostream>
#include <stdexcept>
#include <cstdint>
{'std::array<unsigned, 9> rsim_conditional_evaluations{};' if native else ''}
static unsigned foreign_calls = 0;
extern "C" unsigned rsim_conditional_call(unsigned value, unsigned again) {{ ++foreign_calls; return value + again + 5; }}
int main() {{
  {'rsim_pRsimConditionals::Model' if native else 'VRsimConditionals'} dut;
  std::uint64_t tick, {', '.join(CONDITIONAL_INPUTS)};
  std::cin >> std::hex; std::cout << std::hex;
  while (std::cin >> tick >> {' >> '.join(CONDITIONAL_INPUTS)}) {{
    {'rsim_conditional_evaluations.fill(0); const auto calls_before = foreign_calls;' if native else 'dut.clock = 0; dut.eval();'}
    {assignments}
    dut.eval(); dut.eval();
    if (tick) {{ {'dut.tick();' if native else 'dut.clock = 1; dut.eval();'} }}
    {checks}
    std::cout << {observes} << '\\n';
  }}
  {retry}
}}
'''


def run_conditional_suite(work, run, compare, differential, onehot_width=None):
    fixture = "RsimConditionals" + (str(onehot_width) if onehot_width else "")
    label = fixture.lower()
    original = (work / f'{fixture}.cpp').read_text()
    for index, name in enumerate(CONDITIONAL_PROBES):
        # Input identities survive schedule renumbering and helper splitting.
        port = re.escape('inputs.p' + name.replace('_', '_u'))
        ids = set(re.findall(r'v(\d+) = \(' + port + r'\)', original))
        crossing = (r'(scratch\.g\d+\[\d+\]) = \(' + port +
                    r'\)[^\n]*;\n\s*\[\[maybe_unused\]\] const std::uint64_t v(\d+) = \1;')
        ids.update(value for _, value in re.findall(crossing, original))
        if len(ids) != 1:
            raise AssertionError(f'cannot identify input producer for {name}: {ids}')
        value = next(iter(ids))
        pattern = r'(?m)^([^\n]*\(v' + value + r' \* v\d+\)[^\n]*;)$'
        original, count = re.subn(pattern, rf'  ++rsim_conditional_evaluations[{index}];\n\1', original)
        if count == 0:
            raise AssertionError(f'no computation probe for {name}')
    source = work / f'{label}-instrumented.cpp'
    source.write_text('#include <array>\nextern std::array<unsigned, 9> rsim_conditional_evaluations;\n' + original)
    main = work / f'{label}-main.cpp'
    main.write_text(conditional_driver(True).replace('RsimConditionals', fixture))
    run(shlex.split(os.environ.get('CXX', 'c++')) +
        ['-std=c++17', '-O0', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
         '-fno-sanitize-recover=all', str(source), str(main), '-o', str(work / f'{label}-native')], work, f'{label}-build')
    stimulus, expected = conditional_stimuli()
    compare(run([str(work / f'{label}-native')], work, f'{label}-native', stimulus), expected, 'rsim conditionals')
    if differential:
        reference = work / f'{label}-reference.cpp'
        reference.write_text(conditional_driver(False).replace('RsimConditionals', fixture))
        run(['verilator', '--cc', '--exe', '--build', '--assert', '-j', '2', '--top-module', fixture,
             '--Mdir', str(work / f'{label}-obj'), str(work / f'{fixture}.sv'), str(reference)], work, f'{label}-verilator')
        compare(run([str(work / f'{label}-obj/V{fixture}')], work, f'{label}-reference', stimulus), expected, 'SV conditionals')
    return len(expected)


BOOLEAN_INPUTS = ('and_data', 'or_data', 'nested_data', 'mux_data', 'shared_data',
                  'wide_data', 'repeat_data', 'reg_data', 'row_data')
BOOLEAN_OUTPUTS = ('both', 'either', 'nested', 'selected', 'gated', 'shared',
                   'wide', 'repeated', 'captured', 'rows', 'paired', 'tap')


def boolean_driver(native):
    def inp(name):
        return 'dut.inputs.p' + name.replace('_', '_u') if native else 'dut.' + name
    def out(name):
        return 'dut.outputs().p' + name if native else 'dut.' + name
    inputs = ('reset', 'a', 'b') + BOOLEAN_INPUTS
    assignments = ' '.join(f'{inp(name)} = {name};' for name in inputs)
    checks = '''
    // Two explicit evals, plus pre-edge and output refresh on each tick.
    // The shared predicate is unconditional only in the output phase.
    const unsigned observations = 2 + 2 * tick;
    const std::array<unsigned, 9> expected = {
      observations * unsigned(a), observations * !b, observations * (a && !b),
      observations * (a && b), 2 + unsigned(tick) + unsigned(tick && a), observations, observations,
      unsigned(tick && !reset && a), 16 * observations * unsigned(a || b)};
    if (rsim_boolean_evaluations != expected)
      throw std::logic_error("Boolean producer execution count");
''' if native else ''
    return f'''// SPDX-License-Identifier: Apache-2.0
#include "{'RsimBooleanGates.hpp' if native else 'VRsimBooleanGates.h'}"
#include <array>
#include <iostream>
#include <stdexcept>
#include <cstdint>
{'std::array<unsigned, 9> rsim_boolean_evaluations{};' if native else ''}
int main() {{
  {'rsim_pRsimBooleanGates::Model' if native else 'VRsimBooleanGates'} dut;
  std::uint64_t tick, {', '.join(inputs)};
  std::cin >> std::hex; std::cout << std::hex;
  while (std::cin >> tick >> {' >> '.join(inputs)}) {{
    {'rsim_boolean_evaluations.fill(0);' if native else 'dut.clock = 0; dut.eval();'}
    {assignments}
    dut.eval(); dut.eval();
    if (tick) {{ {'dut.tick();' if native else 'dut.clock = 1; dut.eval();'} }}
    {checks}
    std::cout << {" << ' ' << ".join("std::uint64_t(" + out(name) + ")" for name in BOOLEAN_OUTPUTS)} << '\\n';
  }}
}}
'''


def run_boolean_suite(work, run, compare, differential):
    original = (work / 'RsimBooleanGates.cpp').read_text()
    for index, name in enumerate(BOOLEAN_INPUTS):
        port = re.escape('inputs.p' + name.replace('_', '_u'))
        ids = set(re.findall(r'v(\d+) = \(' + port + r'\)', original))
        crossing = (r'(scratch\.g\d+\[\d+\]) = \(' + port +
                    r'\)[^\n]*;\n\s*\[\[maybe_unused\]\] const std::uint64_t v(\d+) = \1;')
        ids.update(value for _, value in re.findall(crossing, original))
        if len(ids) != 1:
            raise AssertionError(f'cannot identify Boolean probe input {name}: {ids}')
        pattern = r'(?m)^([^\n]*\(v' + next(iter(ids)) + r' \* v\d+\)[^\n]*;)$'
        original, count = re.subn(pattern, rf'  ++rsim_boolean_evaluations[{index}];\n\1', original)
        if count != {"reg_data": 1, "row_data": 32}.get(name, 2):
            raise AssertionError(f'unexpected Boolean computation probe count for {name}: {count}')
    source = work / 'boolean-instrumented.cpp'
    source.write_text('#include <array>\nextern std::array<unsigned, 9> rsim_boolean_evaluations;\n' + original)
    main = work / 'boolean-main.cpp'
    main.write_text(boolean_driver(True))
    run(shlex.split(os.environ.get('CXX', 'c++')) +
        ['-std=c++17', '-O0', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
         '-fno-sanitize-recover=all', str(source), str(main), '-o', str(work / 'boolean-native')], work, 'boolean-build')
    rng = random.Random(82471)
    rows, expected = [], []
    captured = 0
    for _ in range(24):
        for tick in (0, 1):
            for reset in (0, 1):
                for a in (0, 1):
                    for b in (0, 1):
                        data = [rng.randrange(256) for _ in BOOLEAN_INPUTS]
                        product = [(value * 3) & 255 for value in data]
                        predicates = [int(value < 73) for value in product]
                        if tick:
                            captured = 0 if reset else a & predicates[7]
                        row_data = data[-1]
                        hits = sum(1 << i for i in range(16)
                                   if a and (row_data * (2 * i + 3)) % 256 < 73)
                        mask = (1 << row_data) & 0xffff if b else hits
                        rows.append([tick, reset, a, b] + data)
                        expected.append([a & predicates[0], b | predicates[1],
                                         a & (b | predicates[2]), a & b & predicates[3],
                                         a & predicates[4], predicates[4], a & product[5],
                                         predicates[6], captured, mask, hits if b else 0, mask & 1])
    stimulus = '\n'.join(' '.join(f'{v:x}' for v in row) for row in rows) + '\n'
    compare(run([str(work / 'boolean-native')], work, 'boolean-native', stimulus), expected, 'rsim Boolean gates')
    if differential:
        reference = work / 'boolean-reference.cpp'
        reference.write_text(boolean_driver(False))
        run(['verilator', '--cc', '--exe', '--build', '--assert', '-j', '2', '--top-module', 'RsimBooleanGates',
             '--Mdir', str(work / 'boolean-obj'), str(work / 'RsimBooleanGates.sv'), str(reference)], work, 'boolean-verilator')
        compare(run([str(work / 'boolean-obj/VRsimBooleanGates')], work, 'boolean-reference', stimulus), expected, 'SV Boolean gates')
    return len(expected)
