#!/usr/bin/env bash
# Tests C++ live/replay parity and native Trace Processor queries.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
repo_dir="$(cd "$(dirname "$0")/../.." && pwd)"
stream_test_dir="$(mktemp -d /tmp/rheg-perfetto.XXXXXX)"
trap 'rm -rf "$stream_test_dir"' EXIT
: "${TRACE_PROCESSOR:?Set TRACE_PROCESSOR to the native trace_processor_shell executable}"
cd "$repo_dir"
CXXFLAGS='-Wall -Wextra -Werror' moon run rhodium:trace-test-binaries
mkdir -p "$stream_test_dir/build"
for binary in event-perfetto-test event-stream-test rheg-perfetto; do
  cp "$repo_dir/.rhodium-cache/moon/trace/$binary" "$stream_test_dir/build/$binary"
done
"$stream_test_dir/build/event-perfetto-test" "$stream_test_dir/build"
"$stream_test_dir/build/rheg-perfetto" "$stream_test_dir/build/instances.pftrace.json" > "$stream_test_dir/instances-replay.pftrace"
cmp "$stream_test_dir/build/instances.pftrace" "$stream_test_dir/instances-replay.pftrace"
"$stream_test_dir/build/rheg-perfetto" --tracks "$stream_test_dir/build/shared-tracks.pftrace.tracks.json" "$stream_test_dir/build/shared-tracks.pftrace.json" > "$stream_test_dir/shared-replay.pftrace"
cmp "$stream_test_dir/build/shared-tracks.pftrace" "$stream_test_dir/shared-replay.pftrace"
"$stream_test_dir/build/rheg-perfetto" --gzip --tracks "$stream_test_dir/build/shared-tracks.pftrace.tracks.json" "$stream_test_dir/build/shared-tracks.pftrace.json" > "$stream_test_dir/shared-replay.pftrace.gz"
gzip -dc "$stream_test_dir/shared-replay.pftrace.gz" | cmp - "$stream_test_dir/shared-replay.pftrace"
if "$stream_test_dir/build/rheg-perfetto" --tracks "$stream_test_dir/missing.json" "$stream_test_dir/build/shared-tracks.pftrace.json" > "$stream_test_dir/rejected.pftrace" 2> "$stream_test_dir/rejected.log"; then
  echo 'Expected missing track configuration to fail' >&2
  exit 1
fi
test ! -s "$stream_test_dir/rejected.pftrace"
"$stream_test_dir/build/event-stream-test" "$stream_test_dir/snapshot.json" "$stream_test_dir/live.pftrace"
"$stream_test_dir/build/rheg-perfetto" "$stream_test_dir/snapshot.json" > "$stream_test_dir/replay.pftrace"
cmp "$stream_test_dir/live.pftrace" "$stream_test_dir/replay.pftrace"
"$stream_test_dir/build/event-stream-test" "$stream_test_dir/gzip-snapshot.json" "$stream_test_dir/live.pftrace.gz" --gzip
"$stream_test_dir/build/rheg-perfetto" --gzip "$stream_test_dir/snapshot.json" > "$stream_test_dir/replay.pftrace.gz"
for mode in live replay; do
  gzip -t "$stream_test_dir/$mode.pftrace.gz"
  gzip -dc "$stream_test_dir/$mode.pftrace.gz" | cmp - "$stream_test_dir/$mode.pftrace"
done
assert_query() {
  local actual
  if ! actual=$("$TRACE_PROCESSOR" query "$1" "$2" 2> "$stream_test_dir/processor.log"); then
    cat "$stream_test_dir/processor.log" >&2
    exit 1
  fi
  if [[ "$actual" != $'"ok"\n1' ]]; then
    printf 'Unexpected Trace Processor result: %s\n' "$actual" >&2
    printf 'Query: %s\n' "$2" >&2
    cat "$stream_test_dir/processor.log" >&2
    exit 1
  fi
}
assert_query "$stream_test_dir/build/hierarchy.pftrace.moved" "SELECT count(*)=3 AND sum(s.name='stall')=1 AND sum(s.name='rxdat')=2 AND (SELECT count(*) FROM flow)=2 AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN track g ON g.id=t.parent_id JOIN track p ON p.id=g.parent_id WHERE t.name='data' AND g.name='bus' AND p.name='dcache'"
assert_query "$stream_test_dir/build/phased-residency.pftrace" "WITH expected(name,ts,dur,seq) AS (VALUES ('Issue',10,20,'0'),('Receive',30,30,'0'),('Complete',60,10,'0'),('Issue',70,-1,'1')) SELECT count(*)=4 AND count(DISTINCT s.track_id)=1 AND max(s.depth)=0 AND sum(s.dur=e.dur AND EXTRACT_ARG(s.arg_set_id,'debug.sequence')=e.seq AND EXTRACT_ARG(s.arg_set_id,'debug.phase')=e.name)=4 AND sum(CASE WHEN e.dur=-1 THEN EXTRACT_ARG(s.arg_set_id,'debug.duration_cycles') IS NULL ELSE EXTRACT_ARG(s.arg_set_id,'debug.duration_cycles')=e.dur/10 END)=4 AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN expected e ON e.ts=s.ts AND e.name=s.name WHERE t.name='refill'"
assert_query "$stream_test_dir/build/phased-residency.pftrace" "SELECT count(*)=1 AND min(a.name)='Issue' AND min(b.name)='done' AS ok FROM flow f JOIN slice a ON a.id=f.slice_out JOIN slice b ON b.id=f.slice_in"
assert_query "$stream_test_dir/build/phased-residency.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/instances.pftrace" "SELECT count(*)=2 AND count(DISTINCT id)=2 AND count(DISTINCT parent_id)=1 AS ok FROM track WHERE name='hart[7]'"
assert_query "$stream_test_dir/build/instances.pftrace" "WITH RECURSIVE paths(id,path) AS (SELECT id,name FROM track WHERE parent_id IS NULL UNION ALL SELECT t.id,p.path||'/'||t.name FROM track t JOIN paths p ON t.parent_id=p.id) SELECT count(*)=4 AND count(DISTINCT s.track_id)=4 AND sum(p.path='Instances/chip[3]/unit/hart[7]/'||s.name)=4 AND sum(extract_arg(t.source_arg_set_id,'description') IS NOT NULL AND json_extract(extract_arg(t.source_arg_set_id,'description'),'$.label')='unit/'||s.name)=4 AND min(dur)=10 AND max(dur)=10 AS ok FROM slice s JOIN paths p ON p.id=s.track_id JOIN track t ON t.id=p.id WHERE s.name IN ('request','result')"
assert_query "$stream_test_dir/build/instances.pftrace" "SELECT count(*)=2 AND sum(a.name='request' AND at.parent_id=bt.parent_id)=2 AS ok FROM flow f JOIN slice a ON a.id=f.slice_out JOIN slice b ON b.id=f.slice_in JOIN track at ON at.id=a.track_id JOIN track bt ON bt.id=b.track_id WHERE b.name='result'"
assert_query "$stream_test_dir/build/instances.pftrace" "SELECT count(*)=2 AND sum(name='stall' AND dur=20)=1 AND sum(name='resident' AND dur=40)=1 AS ok FROM slice WHERE name IN ('stall','resident')"
assert_query "$stream_test_dir/build/instances.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/residency.pftrace" "SELECT count(*)=2 AND min(dur)=40 AND max(dur)=40 AND max(depth)=0 AND count(DISTINCT track_id)=1 AS ok FROM slice s JOIN track t ON t.id=s.track_id WHERE t.name='sequencer'"
assert_query "$stream_test_dir/build/residency.pftrace" "WITH expected(start,admission) AS (VALUES(10,0),(50,4)) SELECT count(*)=2 AND sum(s.ts=e.start AND CAST(EXTRACT_ARG(s.arg_set_id,'debug.cycle') AS INT)=e.admission)=2 AND max(s.ts+s.dur)=90 AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN expected e ON CAST(EXTRACT_ARG(s.arg_set_id,'debug.cycle') AS INT)=e.admission WHERE t.name='sequencer'"
assert_query "$stream_test_dir/build/residency.pftrace" "SELECT count(*)=3 AND sum(b.ts>=a.ts+a.dur)=1 AS ok FROM flow JOIN slice a ON a.id=flow.slice_out JOIN slice b ON b.id=flow.slice_in"
assert_query "$stream_test_dir/build/residency.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/residency.pftrace.incomplete" "SELECT count(*)=1 AND min(dur)=-1 AS ok FROM slice"
assert_query "$stream_test_dir/build/residency.pftrace" "SELECT count(*)=5 AND sum(EXTRACT_ARG(arg_set_id,'debug.duration_cycles')=4)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.duration_cycles') IS NULL)=3 AS ok FROM slice"
assert_query "$stream_test_dir/build/residency.pftrace.incomplete" "SELECT count(*)=1 AND sum(EXTRACT_ARG(arg_set_id,'debug.duration_cycles') IS NULL)=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/residency.pftrace.one" "SELECT count(*)=1 AND min(dur)=0 AND min(EXTRACT_ARG(arg_set_id,'debug.duration_cycles'))=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/residency.pftrace.wide" "SELECT count(*)=1 AND min(dur)=1000000000 AND min(EXTRACT_ARG(arg_set_id,'debug.duration_cycles'))='18446744073709551615' AS ok FROM slice"
assert_query "$stream_test_dir/build/residency.pftrace.last" "SELECT count(*)=1 AND min(EXTRACT_ARG(arg_set_id,'debug.duration_cycles'))=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/shared-tracks.pftrace.automatic" "SELECT count(*)=6 AND sum(name='s2.issue')=2 AND sum(name='complete')=2 AND sum(name='launch')=2 AS ok FROM track WHERE EXTRACT_ARG(source_arg_set_id,'description') IS NOT NULL"
assert_query "$stream_test_dir/build/shared-tracks.pftrace.automatic" "SELECT count(*)=2 AND count(DISTINCT parent_id)=2 AND sum(json_array_length(EXTRACT_ARG(source_arg_set_id,'description'),'$.sites')=2)=2 AS ok FROM track WHERE name='complete'"
assert_query "$stream_test_dir/build/shared-tracks.pftrace.automatic" "SELECT count(*)=4 AND count(DISTINCT track_id)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.packed'))=2 AND sum(dur=10)=4 AS ok FROM slice WHERE name='complete'"
assert_query "$stream_test_dir/build/shared-tracks.pftrace.automatic" "SELECT count(*)=4 AND sum(p.name='issue' AND pt.parent_id=ct.parent_id)=4 AS ok FROM flow f JOIN slice p ON p.id=f.slice_out JOIN slice c ON c.id=f.slice_in JOIN track pt ON pt.id=p.track_id JOIN track ct ON ct.id=c.track_id WHERE c.name='complete'"
assert_query "$stream_test_dir/build/shared-tracks.pftrace.automatic" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
for suffix in '' .gz; do
  file="$stream_test_dir/build/shared-tracks.pftrace$suffix"
  assert_query "$file" "SELECT count(*)=6 AND sum(name='issue')=2 AND sum(name='complete')=2 AND sum(name='launch')=2 AS ok FROM track WHERE EXTRACT_ARG(source_arg_set_id,'description') IS NOT NULL"
  assert_query "$file" "SELECT count(*)=16 AND sum(s.name='stall' AND s.dur=20)=4 AND sum(s.name!='stall' AND s.dur=10)=12 AND max(s.depth)=0 AS ok FROM slice s"
  assert_query "$file" "SELECT count(*)=8 AND sum(EXTRACT_ARG(arg_set_id,'debug.packed'))=4 AND sum(EXTRACT_ARG(arg_set_id,'debug.address')=42)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.op_index')=42)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.destination')=42)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.byte_mask')=42)=2 AS ok FROM slice WHERE name IN ('issue','complete')"
  assert_query "$file" "SELECT count(*)=4 AND sum(json_array_length(EXTRACT_ARG(source_arg_set_id,'description'),'$.sites')=CASE name WHEN 'issue' THEN 4 ELSE 2 END)=4 AND sum(json_type(EXTRACT_ARG(source_arg_set_id,'description'),'$.fields') IS NULL)=4 AS ok FROM track WHERE name IN ('issue','complete')"
  assert_query "$file" "WITH expected(p,c) AS (VALUES(0,10),(0,30),(0,50),(50,60),(70,80),(80,90)) SELECT count(*)=12 AND sum(pt.parent_id=ct.parent_id)=12 AS ok FROM flow f JOIN slice p ON p.id=f.slice_out JOIN slice c ON c.id=f.slice_in JOIN track pt ON pt.id=p.track_id JOIN track ct ON ct.id=c.track_id JOIN expected e ON p.ts=e.p AND c.ts=e.c"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
done
assert_query "$stream_test_dir/build/shared-tracks.pftrace.prefix" "SELECT count(*)=6 AND sum(name='stall' AND dur=20)=2 AND sum(name='stall' AND dur=-1)=2 AS ok FROM slice"
assert_query "$stream_test_dir/build/scoped-labels.pftrace" "WITH expected(track,label) AS (VALUES('frontend.s0.request','request'),('backend.s0.request','request'),('plain','plain'),('trailing.','trailing.')) SELECT count(*)=4 AND count(DISTINCT s.track_id)=4 AND sum(s.name=e.label AND s.dur=10)=4 AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN expected e ON e.track=t.name"
for suffix in '' .gz; do
  file="$stream_test_dir/build/hierarchy.pftrace$suffix"
  assert_query "$file" "WITH RECURSIVE paths(id,path) AS (SELECT id,name FROM track WHERE parent_id IS NULL UNION ALL SELECT t.id,p.path||'/'||t.name FROM track t JOIN paths p ON t.parent_id=p.id) SELECT count(*)=7 AND sum(p.path='Hierarchy/'||json_extract(EXTRACT_ARG(t.source_arg_set_id,'description'),'$.label'))=7 AS ok FROM track t JOIN paths p USING(id) WHERE EXTRACT_ARG(t.source_arg_set_id,'description') IS NOT NULL"
  assert_query "$file" "SELECT count(*)=6 AND sum(EXTRACT_ARG(source_arg_set_id,'child_ordering')='lexicographic')=6 AND sum(name='y.b')=2 AND sum(name='dcache')=1 AS ok FROM track WHERE EXTRACT_ARG(source_arg_set_id,'description') IS NULL"
  assert_query "$file" "SELECT count(*)=9 AND count(DISTINCT s.track_id)=7 AND sum(s.name='stall' AND s.dur=20 AND t.name='chi.rxdat')=1 AND sum(s.name='c')=2 AND sum(s.name='trailing.')=1 AND sum(t.name='physical/instance/event:7')=1 AS ok FROM slice s JOIN track t ON t.id=s.track_id"
  assert_query "$file" "SELECT count(*)=1 AS ok FROM track WHERE name='chi.rxdat'"
  assert_query "$file" "SELECT count(*)=2 AND sum(pt.name='chi.txreq' AND ct.name='chi.rxdat')=2 AND sum(c.name='stall')=1 AS ok FROM flow f JOIN slice p ON p.id=f.slice_out JOIN track pt ON pt.id=p.track_id JOIN slice c ON c.id=f.slice_in JOIN track ct ON ct.id=c.track_id"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
done
assert_query "$stream_test_dir/build/hierarchy.pftrace.prefix" "SELECT count(*)=2 AND sum(s.name='stall' AND s.dur=-1 AND t.name='chi.rxdat')=1 AND (SELECT count(*) FROM flow)=1 AS ok FROM slice s JOIN track t ON t.id=s.track_id"
assert_query "$stream_test_dir/build/partial.pftrace" "SELECT count(*)=2 AND sum(COALESCE(EXTRACT_ARG(arg_set_id,'debug.ancestry_unknown')='true',0))=1 AND (SELECT count(*) FROM flow)=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/partial.pftrace" "SELECT count(*)=1 AND min(json_extract(EXTRACT_ARG(source_arg_set_id,'description'),'$.ancestry_gaps[0].boundary'))='opaque.output' AS ok FROM track WHERE name='issued'"
assert_query "$stream_test_dir/build/partial.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/partial-stalls.pftrace" "SELECT count(*)=2 AND sum(dur)=30 AND sum(COALESCE(EXTRACT_ARG(arg_set_id,'debug.ancestry_unknown')='true',0))=1 AND sum(ts=10 AND dur=20)=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/stalls.pftrace" "SELECT count(*)=4 AND sum(dur)=50 AND sum(dur=20 AND name='stall')=1 AND sum(ts=10*CAST(EXTRACT_ARG(arg_set_id,'debug.cycle') AS INT))=4 AS ok FROM slice"
assert_query "$stream_test_dir/build/stalls.pftrace" "SELECT count(*)=2 AND sum(a.name='accepted')=2 AND sum(b.name='stall')=1 AND sum(b.name='issued')=1 AS ok FROM flow JOIN slice a ON a.id=flow.slice_out JOIN slice b ON b.id=flow.slice_in"
assert_query "$stream_test_dir/build/stalls.pftrace" "SELECT count(*)=2 AND sum(json_extract(a.string_value,'$.kind')='transfer')=2 AND sum(json_extract(a.string_value,'$.observations[0].kind')='stall' AND json_extract(a.string_value,'$.observations[0].observation_of')='issued' AND json_extract(a.string_value,'$.observations[0].site')=2)=1 AS ok FROM track t JOIN args a ON a.arg_set_id=t.source_arg_set_id WHERE a.key='description'"
assert_query "$stream_test_dir/build/stalls.pftrace" "SELECT count(*)=3 AND sum(s.name='stall')=2 AND sum(s.dur)=40 AND max(s.depth)=0 AS ok FROM slice s JOIN track t ON t.id=s.track_id WHERE t.name='issued'"
assert_query "$stream_test_dir/build/stalls.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/named-stalls.pftrace" "SELECT count(*)=1 AND min(t.name)='decode' AND min(s.name)='stall' AND min(EXTRACT_ARG(s.arg_set_id,'debug.pc'))='0x0000000000001000' AND min(EXTRACT_ARG(s.arg_set_id,'debug.instruction'))='li a0, 5' AND min(EXTRACT_ARG(s.arg_set_id,'debug.reason'))='Blocked' AND min(json_extract(EXTRACT_ARG(t.source_arg_set_id,'description'),'$.site'))=1 AND min(json_extract(EXTRACT_ARG(t.source_arg_set_id,'description'),'$.observations[0].payload_width'))=99 AND min(json_array_length(EXTRACT_ARG(t.source_arg_set_id,'description'),'$.observations[0].fields'))=5 AND min(EXTRACT_ARG(s.arg_set_id,'debug.rheg'))=1 AND min(EXTRACT_ARG(s.arg_set_id,'debug.rheg_site'))=1 AS ok FROM slice s JOIN track t ON t.id=s.track_id"
assert_query "$stream_test_dir/build/stall-runs.pftrace" "WITH expected(track,first,last) AS (VALUES('issue',1,2),('issue',3,3),('issue',4,4),('issue',5,6),('issue',8,8),('issue',10,10),('issue',11,12),('other',1,3)) SELECT count(*)=8 AND sum(s.dur=(last-first+1)*10)=8 AND max(s.depth)=0 AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN expected e ON t.name=e.track AND s.ts=e.first*10 WHERE s.name='stall'"
assert_query "$stream_test_dir/build/stall-runs.pftrace" "SELECT count(*)=12 AND sum(dur)=170 AND sum(name='stall')=8 AND (SELECT count(*) FROM flow)=6 AS ok FROM slice"
assert_query "$stream_test_dir/build/stall-runs.pftrace" "SELECT count(*)=6 AND sum(a.name='source')=5 AND sum(a.name='other')=1 AND sum(b.name='stall')=5 AND sum(b.name='issue')=1 AS ok FROM flow JOIN slice a ON a.id=flow.slice_out JOIN slice b ON b.id=flow.slice_in"
assert_query "$stream_test_dir/build/stall-runs.pftrace.prefix2" "SELECT count(*)=4 AND sum(name='stall' AND dur=-1)=2 AS ok FROM slice"
assert_query "$stream_test_dir/build/stall-runs.pftrace.prefix7" "SELECT count(*)=8 AND min(dur)=10 AND sum(dur)=120 AS ok FROM slice"
assert_query "$stream_test_dir/build/stall-runs.pftrace.maximum" "SELECT count(*)=1 AND min(name)='stall' AND min(ts)=999999999 AND min(dur)=1 AND min(EXTRACT_ARG(arg_set_id,'debug.sequence'))='18446744073709551614' AS ok FROM slice"
assert_query "$stream_test_dir/build/named-stalls.pftrace" "SELECT count(*)=8 AND sum(a.key IN ('debug.cycle','debug.sequence','debug.pc','debug.instruction','debug.reason','debug.rheg','debug.rheg_site','debug.duration_cycles'))=8 AS ok FROM slice s JOIN args a USING(arg_set_id)"
assert_query "$stream_test_dir/build/named-stalls.pftrace" "SELECT count(*)=1 AND min(EXTRACT_ARG(arg_set_id,'debug.duration_cycles'))=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/stall-runs.pftrace" "SELECT count(*)=8 AND sum(EXTRACT_ARG(arg_set_id,'debug.duration_cycles')=dur/10)=8 AS ok FROM slice WHERE name='stall'"
assert_query "$stream_test_dir/build/stall-runs.pftrace.prefix2" "SELECT count(*)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.duration_cycles') IS NULL)=2 AS ok FROM slice WHERE dur=-1"
assert_query "$stream_test_dir/build/stall-runs.pftrace.prefix7" "SELECT count(*)=5 AND sum(EXTRACT_ARG(arg_set_id,'debug.duration_cycles')=dur/10)=5 AS ok FROM slice WHERE name='stall'"
assert_query "$stream_test_dir/build/stall-runs.pftrace.maximum" "SELECT count(*)=1 AND min(EXTRACT_ARG(arg_set_id,'debug.duration_cycles'))=2 AS ok FROM slice"
assert_query "$stream_test_dir/build/stall-runs.pftrace.fractional" "SELECT count(*)=1 AND min(dur)=0 AND min(EXTRACT_ARG(arg_set_id,'debug.duration_cycles'))=2 AS ok FROM slice"
for suffix in '' .prefix2 .prefix7 .maximum; do
  assert_query "$stream_test_dir/build/stall-runs.pftrace$suffix" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
done
for index in 0 1 2; do
  file="$stream_test_dir/live.pftrace.prefix$index"
  bytes=$(wc -c < "$file")
  head -c "$bytes" "$stream_test_dir/live.pftrace" | cmp - "$file"
  case "$index" in
    0) nodes=1; edges=0 ;;
    1) nodes=2; edges=1 ;;
    2) nodes=4; edges=4 ;;
  esac
  assert_query "$file" "SELECT count(*)=$nodes AND sum(dur=10 AND ts=CASE name WHEN 'source' THEN 0 WHEN 'left' THEN 10 ELSE 20 END)=$nodes AS ok FROM slice"
  assert_query "$file" "SELECT count(*)=$nodes AND sum(t.name=s.name)=$nodes AS ok FROM slice s JOIN track t ON t.id=s.track_id"
  assert_query "$file" "SELECT count(*)=$nodes AND count(DISTINCT p.id)=1 AND sum(p.name='StreamTest' AND p.parent_id IS NULL AND EXTRACT_ARG(p.source_arg_set_id,'child_ordering')='lexicographic')=$nodes AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN track p ON p.id=t.parent_id"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM slice s JOIN thread_track t ON t.id=s.track_id"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM process_track"
  assert_query "$file" "SELECT count(*)=$edges AS ok FROM flow"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
  # Argument sets can now be shared by same-cycle events on different tracks.
  assert_query "$file" "SELECT count(*)=$nodes AND min(string_value)='9007199254740993' AND max(string_value)='9007199254740993' AS ok FROM slice JOIN args USING(arg_set_id) WHERE key='debug.sequence'"
  assert_query "$file" "SELECT count(*)=1 AND min(EXTRACT_ARG(arg_set_id,'debug.pc'))='0xfedcba9876543210' AND min(EXTRACT_ARG(arg_set_id,'debug.instruction'))='0x89abcdef' AND min(EXTRACT_ARG(arg_set_id,'debug.fault'))=1 AND min(EXTRACT_ARG(arg_set_id,'debug.count'))=19 AND min(EXTRACT_ARG(arg_set_id,'debug.delta'))=-7 AND min(EXTRACT_ARG(arg_set_id,'debug.wide'))='36893488147419103231' AS ok FROM slice WHERE name='source'"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM args WHERE key IN ('debug.payload_width','debug.payload_words_lsw_first')"
  assert_query "$file" "SELECT count(*)=0 AS ok FROM slice s JOIN args a USING(arg_set_id) WHERE a.key NOT IN ('debug.sequence','debug.cycle','debug.pc','debug.instruction','debug.fault','debug.count','debug.delta','debug.wide')"
  assert_query "$file" "SELECT count(*)=1 AND min(str_value)='100000000' AS ok FROM metadata WHERE name='cr-rheg.clock_frequency_hz'"
  assert_query "$file" "SELECT count(*)=1 AND min(str_value)='9' AS ok FROM metadata WHERE name='cr-rheg.epoch_id'"
  assert_query "$file" "SELECT count(*)=1 AND min(json_extract(a.string_value,'$.site_id'))='top/source' AND min(json_extract(a.string_value,'$.payload_width'))=172 AND min(json_array_length(a.string_value,'$.fields'))=6 AS ok FROM track t JOIN args a ON a.arg_set_id=t.source_arg_set_id WHERE t.name='source' AND a.key='description'"
done
for mode in live replay; do
  assert_query "$stream_test_dir/$mode.pftrace.gz" "SELECT (SELECT count(*) FROM slice)=4 AND (SELECT count(*) FROM flow)=4 AND count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
done
assert_query "$stream_test_dir/build/compressed.pftrace.gz" "SELECT count(*)=10000 AND min(ts)=30 AND max(ts)=100020 AND sum(dur=10)=10000 AS ok FROM slice"
assert_query "$stream_test_dir/build/compressed.pftrace.gz" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/enums.pftrace" "WITH expected(track,seq,value) AS (VALUES('cache.txreq','0','ReadShared'),('cache.txreq','1','ReadClean'),('cache.txreq','2','0x7f'),('cache.txrsp','0','SnpResp'),('cache.txrsp','1','CompAck'),('cache.txrsp','2','0x7f'),('unselected','0','NotALabel'),('unselected','1','0x02'),('unselected','2','0x7f'),('wide','0','All'),('wide','1','All'),('wide','2','All')) SELECT count(*)=12 AND sum(s.dur=10 AND s.ts=10*CAST(e.seq AS INT))=12 AND sum(s.name=CASE t.name WHEN 'unselected' THEN 'unselected' ELSE e.value END)=12 AND sum(EXTRACT_ARG(s.arg_set_id,CASE t.name WHEN 'cache.txrsp' THEN 'debug.operation' ELSE 'debug.opcode' END)=e.value)=12 AS ok FROM slice s JOIN track t ON t.id=s.track_id JOIN expected e ON e.track=t.name AND e.seq=EXTRACT_ARG(s.arg_set_id,'debug.sequence')"
assert_query "$stream_test_dir/build/enums.pftrace" "SELECT count(*)=12 AND sum(value_type='string')=12 AS ok FROM slice s JOIN args a USING(arg_set_id) WHERE a.key IN ('debug.opcode','debug.operation')"
assert_query "$stream_test_dir/build/enums.pftrace" "SELECT count(*)=4 AND sum(json_array_length(a.string_value,'$.fields[0].symbols')>0)=4 AND sum(COALESCE(json_extract(a.string_value,'$.fields[0].label'),0))=3 AS ok FROM track t JOIN args a ON a.arg_set_id=t.source_arg_set_id WHERE a.key='description'"
assert_query "$stream_test_dir/build/enums.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/enums.pftrace.override" "SELECT count(*)=1 AND min(s.name)='Explicit' AND min(t.name)='decode' AND min(EXTRACT_ARG(s.arg_set_id,'debug.opcode'))='li a0, 5' AND min(EXTRACT_ARG(s.arg_set_id,'debug.instruction'))='Explicit' AS ok FROM slice s JOIN track t ON t.id=s.track_id"
assert_query "$stream_test_dir/build/riscv64.pftrace" "WITH expected(seq,asm) AS (VALUES('0','li a0, 5'),('1','csrr a0, mhartid'),('2','j 0x1008'),('3','j 0x2008'),('4','ld a0, 0(a0)'),('5','fadd.s fa0, fa0, fa1'),('6','c.nop'),('7','0xffffffff'),('8','j 0xfffffffffffffffc'),('9','auipc a0, 0x0')) SELECT count(*)=10 AND sum(EXTRACT_ARG(s.arg_set_id,'debug.opcode')=e.asm)=10 AND sum(length(EXTRACT_ARG(s.arg_set_id,'debug.instruction'))=10)=10 AS ok FROM slice s JOIN expected e ON e.seq=EXTRACT_ARG(s.arg_set_id,'debug.sequence')"
assert_query "$stream_test_dir/build/riscv32.pftrace" "WITH expected(seq,asm) AS (VALUES('4','0x00053503'),('5','0x00b50553'),('6','0x00000001'),('8','j 0xfffffffc')) SELECT count(*)=4 AND sum(EXTRACT_ARG(s.arg_set_id,'debug.opcode')=e.asm)=4 AS ok FROM slice s JOIN expected e ON e.seq=EXTRACT_ARG(s.arg_set_id,'debug.sequence')"
assert_query "$stream_test_dir/build/riscv16.pftrace" "SELECT count(*)=2 AND sum(EXTRACT_ARG(arg_set_id,'debug.opcode')='c.nop')=1 AND sum(EXTRACT_ARG(arg_set_id,'debug.opcode')='c.unimp')=1 AS ok FROM slice"
assert_query "$stream_test_dir/build/interning.pftrace" "SELECT count(*)=5002 AND sum(name='li' AND EXTRACT_ARG(arg_set_id,'debug.opcode')='li a0, 5' AND EXTRACT_ARG(arg_set_id,'debug.instruction')='0x00500513' AND EXTRACT_ARG(arg_set_id,'debug.address')=printf('0x%016x',4096+4*CASE CAST(EXTRACT_ARG(arg_set_id,'debug.sequence') AS INT) WHEN 5000 THEN 0 WHEN 5001 THEN 4999 ELSE CAST(EXTRACT_ARG(arg_set_id,'debug.sequence') AS INT) END))=5002 AS ok FROM slice"
assert_query "$stream_test_dir/build/interning.pftrace" "SELECT count(*)=0 AS ok FROM stats WHERE value!=0 AND (severity='error' OR name='track_event_parser_errors' OR name GLOB 'flow_*')"
assert_query "$stream_test_dir/build/terminal.pftrace" "SELECT count(*)=1 AND min(a.name)='accepted' AND min(b.name)='issued' AND min(a.ts)=0 AND min(b.ts)=6 AS ok FROM flow JOIN slice a ON a.id=flow.slice_out JOIN slice b ON b.id=flow.slice_in"
for fixture in riscv64 riscv64-properties riscv32 riscv16; do
  assert_query "$stream_test_dir/build/$fixture.pftrace" "WITH decoded AS (SELECT s.*, EXTRACT_ARG(s.arg_set_id,'debug.opcode')||' ' AS assembly FROM slice s) SELECT count(*)>0 AND sum(s.name=substr(s.assembly,1,instr(s.assembly,' ')-1) AND t.name='decode' AND s.dur=10 AND s.ts=10*CAST(EXTRACT_ARG(s.arg_set_id,'debug.cycle') AS INT))=count(*) AS ok FROM decoded s JOIN track t ON t.id=s.track_id"
done
assert_query "$stream_test_dir/build/multiple-instructions.pftrace" "SELECT count(*)=10 AND sum(s.name='decode' AND t.name='decode' AND EXTRACT_ARG(s.arg_set_id,'debug.opcode')=EXTRACT_ARG(s.arg_set_id,'debug.instruction'))=10 AS ok FROM slice s JOIN track t ON t.id=s.track_id"
assert_query "$stream_test_dir/build/riscv64.pftrace" "SELECT count(*)=1 AND min(json_extract(a.string_value,'$.fields[1].isa'))='rv64imafdc_zicsr' AND min(json_extract(a.string_value,'$.fields[1].pc'))='address' AS ok FROM track t JOIN args a ON a.arg_set_id=t.source_arg_set_id WHERE t.name='decode' AND a.key='description'"
assert_query "$stream_test_dir/build/riscv64-properties.pftrace" "SELECT count(*)=1 AND min(json_extract(a.string_value,'$.fields[1].isa'))='rv64imafdcb_ssnpm_supm_za64rs_zba_zbb_zbs_zcmop_zic64b_zicbop_zicboz_zawrs_zihintpause_zihintntl_zicntr_zicond_zicsr_zifencei_zihpm_zimop_zkt' AS ok FROM track t JOIN args a ON a.arg_set_id=t.source_arg_set_id WHERE t.name='decode' AND a.key='description'"
assert_query "$stream_test_dir/build/riscv64-properties.pftrace" "SELECT count(*)=10 AND sum(name='li' AND EXTRACT_ARG(arg_set_id,'debug.opcode')='li a0, 5')=1 AND sum(name='fadd.s')=1 AND sum(name='c.nop')=1 AND sum(name='0xffffffff')=1 AS ok FROM slice"
assert_query "$stream_test_dir/live.pftrace.prefix1" "SELECT count(*)=1 AND min(a.name)='source' AND min(b.name)='left' AS ok FROM flow JOIN slice a ON a.id=flow.slice_out JOIN slice b ON b.id=flow.slice_in"
assert_query "$stream_test_dir/live.pftrace" "SELECT count(*)=4 AND count(DISTINCT a.name||'->'||b.name)=4 AND sum((a.name||'->'||b.name) IN ('source->left','source->right','left->join','right->join'))=4 AS ok FROM flow JOIN slice a ON a.id=flow.slice_out JOIN slice b ON b.id=flow.slice_in"
assert_query "$stream_test_dir/build/precision.pftrace" "SELECT count(*)=3 AND min(ts)=0 AND max(ts)=6 AND sum(ts)=9 AND min(dur)=3 AND max(dur)=4 AND sum(dur)=10 AND max(depth)=0 AS ok FROM slice"
assert_query "$stream_test_dir/build/precision.pftrace" "SELECT count(*)=1 AND min(str_value)='18446744073709551615' AS ok FROM metadata WHERE name='cr-rheg.epoch_id'"
assert_query "$stream_test_dir/build/precision.pftrace" "SELECT count(*)=0 AS ok FROM slice s JOIN args a USING(arg_set_id) WHERE a.key IN ('debug.site','debug.site_id','debug.source_location','debug.epoch_id','debug.clock_frequency_hz','debug.payload_width')"
assert_query "$stream_test_dir/build/precision.pftrace" "SELECT count(*)=1 AND min(json_extract(a.string_value,'$.site_id'))='root/accepted' AND min(json_extract(a.string_value,'$.source_location'))='fixture.rhdl:17' AND min(json_extract(a.string_value,'$.payload_width'))=8 AS ok FROM track t JOIN args a ON a.arg_set_id=t.source_arg_set_id WHERE t.name='accepted' AND a.key='description'"
assert_query "$stream_test_dir/build/empty.pftrace" "SELECT count(*)=0 AS ok FROM slice"
assert_query "$stream_test_dir/build/empty.pftrace" "SELECT count(*)=1 AND min(str_value)='1' AS ok FROM metadata WHERE name='cr-rheg.clock_frequency_hz'"
assert_query "$stream_test_dir/build/last-cycle.pftrace" "SELECT count(*)=1 AND min(ts)=1000000000 AND min(dur)=0 AS ok FROM slice"
assert_query "$stream_test_dir/build/repeated-label.pftrace" "SELECT count(*)=3 AND count(DISTINCT track_id)=1 AND sum(name='accepted')=3 AS ok FROM slice"
if "$stream_test_dir/build/rheg-perfetto" "$stream_test_dir/nonexistent.json" > "$stream_test_dir/invalid.pftrace" 2> "$stream_test_dir/invalid.log"; then
  echo 'Converter accepted missing input' >&2
  exit 1
fi
test ! -s "$stream_test_dir/invalid.pftrace"
if "$stream_test_dir/build/rheg-perfetto" --unknown "$stream_test_dir/snapshot.json" > "$stream_test_dir/invalid.pftrace" 2> "$stream_test_dir/invalid.log"; then
  echo 'Converter accepted unknown option' >&2
  exit 1
fi
test ! -s "$stream_test_dir/invalid.pftrace"
"$TRACE_PROCESSOR" --version
echo 'C++ live/replay and native Perfetto interoperability tests passed'
