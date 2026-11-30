/* Projects exact RHEG captures into Perfetto v58.2 packets and parses saved snapshots. */
// SPDX-License-Identifier: Apache-2.0
#include "rheg_perfetto.h"
#include <nlohmann/json.hpp>
#include <disasm.h>
#include <zlib.h>
#include <charconv>
#include <algorithm>
#include <array>
#include <limits>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace rheg {
namespace {
using Json = nlohmann::json;
/* Reports malformed inputs and exporter contract violations as exceptions. */
void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
/* Reads exact unsigned JSON integers or decimal strings, rejecting overflow and coercion. */
std::uint64_t number(const Json& value, std::uint64_t maximum = UINT64_MAX) {
  std::uint64_t result = 0;
  if (value.is_string()) {
    const auto& s = value.get_ref<const std::string&>();
    require(!s.empty() && s.find_first_not_of("0123456789") == std::string::npos,
            "expected unsigned decimal integer");
    auto parsed = std::from_chars(s.data(), s.data() + s.size(), result);
    require(parsed.ec == std::errc() && parsed.ptr == s.data() + s.size(), "integer overflow");
  } else {
    require(value.is_number_unsigned() || (value.is_number_integer() && value.get<std::int64_t>() >= 0),
            "expected unsigned integer, not floating-point or boolean");
    result = value.get<std::uint64_t>();
  }
  require(result <= maximum, "integer out of range");
  return result;
}
/* Parses bounded-depth JSON, rejecting duplicate object keys and input-stream failures. */
Json parse(std::istream& input) {
  std::vector<std::set<std::string>> keys;
  auto result = Json::parse(input, [&](int depth, Json::parse_event_t event, Json& value) {
    require(depth < 256, "trace JSON nesting limit exceeded");
    if (event == Json::parse_event_t::object_start) keys.emplace_back();
    if (event == Json::parse_event_t::key)
      require(keys.back().insert(value.get<std::string>()).second, "duplicate JSON key");
    if (event == Json::parse_event_t::object_end) keys.pop_back();
    return true;
  });
  require(!input.bad(), "trace input read failed");
  return result;
}
/* Applies the same strict JSON parser to compiler metadata held in memory. */
Json parse(const std::string& text) {
  std::istringstream input(text);
  return parse(input);
}
/* Checks the expected format discriminator before interpreting an envelope. */
void format(const Json& value, const char* name) {
  require(value.at("format") == name, "unexpected trace format");
}
/* Carries display metadata separately from numeric graph identities and payload schemas. */
struct Site { std::string id, label, source, kind, observation_of, group, track_name; };
/* Splits explicit slash labels into display groups, not hardware or filesystem paths;
   legacy hardware IDs remain flat. */
void display_path(Site& site, const std::string& path) {
  site.group.clear();
  std::size_t start = 0;
  while (true) {
    const auto slash = path.find('/', start);
    const auto end = slash == std::string::npos ? path.size() : slash;
    require(end > start, "event label has an empty hierarchy segment");
    if (slash == std::string::npos) {
      site.track_name = path.substr(start);
      if (start) site.group = path.substr(0, start - 1);
      return;
    }
    start = slash + 1;
  }
}
/* Finds a display group's immediate slash-separated parent without normalizing its path. */
std::string parent_path(const std::string& path) {
  const auto slash = path.rfind('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}
/* Combines validated compiler metadata with presentation-only track sharing and gap details. */
struct Description {
  Manifest manifest;
  std::string top;
  std::vector<Site> sites;
  // Optional static display parent of each instance, relative to its enclosing scope.
  std::vector<std::string> instance_groups;
  std::vector<std::uint32_t> track_sites;
  std::vector<bool> shared_tracks;
  std::vector<Site> track_displays;
  std::set<std::uint32_t> grouped_tracks;
  std::map<std::uint32_t, Json> gaps;
};
/* Validates a manifest and resolves explicit and automatic exclusive track groups;
   stall observers follow their transfer's track without becoming lineage sources. */
Description describe(const Json& json, const PerfettoTrackGroups& track_groups = {},
                     const PerfettoTrackPaths& paths = {}) {
  format(json, "rhodium-event-graph");
  Description result;
  result.manifest.json = json.dump();
  result.top = json.at("top").get<std::string>();
  const auto& sites = json.at("sites");
  require(sites.is_array() && !sites.empty() && sites.size() < INT32_MAX, "invalid manifest site table");
  std::map<std::string, std::uint32_t> ids;
  const bool named = sites.front().contains("fields");
  for (const auto& site : sites) {
    const auto id = site.at("id").get<std::string>();
    require(!id.empty() && ids.emplace(id, ids.size()).second, "duplicate or empty site identity");
    result.sites.push_back({id, site.value("label", id), site.value("source_location", std::string("<unknown>")),
                           site.value("kind", std::string("transfer")), site.value("observation_of", std::string()), {}, {}});
    if (site.contains("label")) display_path(result.sites.back(), result.sites.back().label);
    else result.sites.back().track_name = id;
    const auto& display = result.sites.back();
    require(display.kind == "transfer" || display.kind == "stall" || display.kind == "residency", "unsupported event kind");
    if (display.kind == "residency") result.manifest.residency_sites.insert(result.sites.size() - 1);
    if (site.value("phased", false)) result.manifest.phased_sites.insert(result.sites.size() - 1);
    require((display.kind == "stall") == !display.observation_of.empty(), "stall requires observation_of; transfer must not observe another site");
    const auto& width = site.at("payload_width");
    result.manifest.payload_widths.push_back(width == Json(false) ? 0 : number(width, UINT32_MAX));
    require(site.contains("fields") == named, "inconsistent capture schema presence");
    if (named) {
      const auto& fields = site.at("fields");
      require(fields.is_array(), "capture fields must be an array");
      std::vector<Field> captures;
      for (const auto& field : fields) {
        captures.push_back({field.at("name").get<std::string>(),
                           static_cast<std::uint32_t>(number(field.at("width"), UINT32_MAX)),
                           static_cast<std::uint32_t>(number(field.at("offset"), UINT32_MAX)),
                           field.at("encoding").get<std::string>(),
                           field.value("isa", std::string()), field.value("pc", std::string())});
        auto& capture = captures.back();
        capture.label = field.value("label", false);
        if (field.contains("symbols")) {
          require(field.at("symbols").is_array(), "enum symbols must be an array");
          require(capture.encoding == "enum", "symbols require enum capture format");
          for (const auto& symbol : field.at("symbols"))
            capture.symbols.emplace_back(number(symbol.at("value")), symbol.at("name").get<std::string>());
        }
      }
      result.manifest.fields.push_back(std::move(captures));
    }
  }
  if (json.contains("instances")) {
    require(json.at("instances").is_array(), "instances must be an array");
    for (const auto& scope : json.at("instances")) {
      result.manifest.instances.push_back({scope.at("id").get<std::string>(), scope.at("label").get<std::string>(),
                                          static_cast<std::uint32_t>(number(scope.at("width"), 64))});
      auto group = scope.value("under", std::string{});
      require(!scope.contains("under") || (!group.empty() && group.find('/') == std::string::npos),
              "instance display parent must be a single group");
      result.instance_groups.push_back(std::move(group));
    }
    require(json.at("site_instances").is_array(), "site_instances must be an array");
    for (const auto& membership : json.at("site_instances")) {
      require(membership.is_array(), "instance membership must be an array");
      std::vector<std::uint32_t> scopes;
      for (const auto& scope : membership) scopes.push_back(number(scope, UINT32_MAX));
      result.manifest.site_instances.push_back(std::move(scopes));
    }
  } else require(!json.contains("site_instances"), "instance membership without scopes");
  validate_capture_schema(result.manifest);
  /* Returns a site's declared scope chain, with an empty chain for legacy manifests. */
  const auto scopes_for = [&](std::uint32_t site) {
    return result.manifest.site_instances.empty() ? std::vector<std::uint32_t>{} : result.manifest.site_instances.at(site);
  };
  if (json.contains("gaps")) {
    require(json.at("gaps").is_array(), "gaps must be an array");
    for (const auto& gap : json.at("gaps")) {
      auto site = ids.find(gap.at("site").get<std::string>());
      require(site != ids.end(), "unknown gap site");
      const auto boundary = gap.at("boundary").get<std::string>();
      const auto reason = gap.at("reason").get<std::string>();
      require(!boundary.empty() && !reason.empty(), "empty ancestry gap");
      result.gaps[site->second].push_back({{"boundary", boundary}, {"reason", reason}});
    }
  }
  result.shared_tracks.resize(result.sites.size(), false);
  result.track_displays = result.sites;
  // Keep graph IDs, auto-merge keys, slice names and descriptor payloads original.
  // Explicit site groups below still take precedence over this default layout.
  for (auto& display : result.track_displays) {
    const auto it = paths.find(display.label);
    if (it != paths.end()) display_path(display, it->second);
  }
  std::map<std::uint32_t, std::uint32_t> grouped;
  for (const auto& group : track_groups) {
    require(group.sites.size() >= 2, "track group requires at least two transfer sites");
    std::set<std::uint32_t> members;
    for (const auto& id : group.sites) {
      const auto site = ids.find(id);
      require(site != ids.end(), "unknown track group site");
      require(members.empty() || scopes_for(*members.begin()) == scopes_for(site->second), "track group cannot cross instance scopes");
      require(result.sites[site->second].kind != "stall", "track group must name event sites, not stalls");
      require(members.empty() || result.sites[*members.begin()].kind == result.sites[site->second].kind,
              "track group cannot mix residency and transfer sites");
      require(members.insert(site->second).second && !grouped.count(site->second), "duplicate track group site");
    }
    // Canonical UUID and descriptor ordering do not depend on option ordering.
    const auto representative = *members.begin();
    for (auto member : members) grouped.emplace(member, representative);
    result.grouped_tracks.insert(representative);
    result.shared_tracks[representative] = true;
    auto& display = result.track_displays[representative];
    display.label = group.label;
    display_path(display, display.label);
  }
  // Labels identify visual facilities within explicit instance scopes, regardless
  // of the RTL hierarchy. Scope identities, not their runtime values, separate tracks.
  using TrackKey = std::tuple<std::vector<std::uint32_t>, std::string, std::string>;
  std::map<TrackKey, std::vector<std::uint32_t>> same_name;
  for (std::uint32_t i = 0; i < result.sites.size(); ++i)
    if (result.sites[i].kind != "stall" && !grouped.count(i))
      same_name[{scopes_for(i), result.sites[i].label, result.sites[i].kind}].push_back(i);
  for (const auto& [_, members] : same_name) if (members.size() > 1) {
    const auto representative = *std::min_element(members.begin(), members.end());
    for (auto member : members) grouped.emplace(member, representative);
    result.grouped_tracks.insert(representative);
    result.shared_tracks[representative] = true;
  }
  for (std::size_t i = 0; i < result.sites.size(); ++i) {
    const auto& site = result.sites[i];
    auto track = static_cast<std::uint32_t>(i);
    if (site.kind == "stall") {
      auto observed = ids.find(site.observation_of);
      require(observed != ids.end() && result.sites[observed->second].kind == "transfer",
              "stall must observe a transfer site");
      require(scopes_for(i) == scopes_for(observed->second), "stall instance scope differs from transfer");
      track = observed->second;
    }
    if (grouped.count(track)) track = grouped.at(track);
    if (site.kind == "stall") result.shared_tracks[track] = true;
    result.track_sites.push_back(track);
  }
  require(json.at("dependencies").is_array(), "dependencies must be an array");
  for (const auto& edge : json.at("dependencies")) {
    auto parent = ids.find(edge.at("parent").get<std::string>());
    auto child = ids.find(edge.at("child").get<std::string>());
    require(parent != ids.end() && child != ids.end(), "unknown manifest dependency site");
    require(result.sites[parent->second].kind != "stall", "stall cannot supply downstream lineage");
    result.manifest.dependencies.emplace(parent->second, child->second);
  }
  return result;
}
/* Decodes an exact two-element site/sequence reference with site-width checking. */
Ref ref(const Json& value) {
  require(value.is_array() && value.size() == 2, "invalid event reference");
  return {static_cast<std::uint32_t>(number(value[0], UINT32_MAX)), number(value[1])};
}
/* Appends an unsigned varint for this minimal protobuf encoder. Field numbers/types
   use https://github.com/google/perfetto/tree/v58.2/protos/perfetto/trace;
   no generated code, recording service, protobuf runtime, or SDK is required. */
void varint(std::string& out, std::uint64_t n) {
  while (n >= 128) { out.push_back(static_cast<char>((n & 127) | 128)); n >>= 7; }
  out.push_back(static_cast<char>(n));
}
/* Writes a protobuf varint field tag and its integer value. */
void integer(std::string& out, unsigned field, std::uint64_t n) {
  varint(out, std::uint64_t(field) << 3); varint(out, n);
}
/* Writes a protobuf length-delimited field for strings and nested messages. */
void bytes(std::string& out, unsigned field, const std::string& value) {
  varint(out, (std::uint64_t(field) << 3) | 2); varint(out, value.size()); out += value;
}
/* Appends one TracePacket as a repeated packet field in the outer Trace message. */
void packet(std::string& out, const std::string& value) { bytes(out, 1, value); }

/* One sequence owns four independent IID spaces. Admission is bounded; existing
   entries remain valid for the epoch and excess/oversized strings stay inline. */
struct InternedStrings {
  /* Keeps independent IID namespaces for categories, event names, annotation names, and values. */
  enum Kind { Category, Name, AnnotationName, Value };
  /* Tracks string IDs and their admission byte budget, whether staged or committed. */
  struct Dictionary {
    std::map<std::string, std::uint64_t> ids;
    std::size_t bytes = 0;
  };
  std::array<Dictionary, 4> dictionaries;
};
/* Stages bounded dictionary additions and their wire definitions until output succeeds. */
struct PendingInterns {
  InternedStrings& known;
  InternedStrings added;
  std::string pending;
  /* Borrows epoch dictionaries while keeping this operation's new entries separate. */
  explicit PendingInterns(InternedStrings& committed) : known(committed) {}
  /* Reuses or stages an IID, falling back to inline text when admission limits are reached. */
  void reference(std::string& message, unsigned iid_field, unsigned inline_field,
                 InternedStrings::Kind kind, const std::string& value) {
    const auto& prior = known.dictionaries[kind];
    auto& fresh = added.dictionaries[kind];
    auto found = prior.ids.find(value);
    if (found != prior.ids.end()) { integer(message, iid_field, found->second); return; }
    found = fresh.ids.find(value);
    if (found != fresh.ids.end()) { integer(message, iid_field, found->second); return; }
    if (prior.ids.size() + fresh.ids.size() >= 4096 || value.size() > 1024 ||
        prior.bytes + fresh.bytes + value.size() > 1024 * 1024) {
      bytes(message, inline_field, value);
      return;
    }
    const auto iid = prior.ids.size() + fresh.ids.size() + 1;
    fresh.ids.emplace(value, iid); fresh.bytes += value.size();
    std::string entry; integer(entry, 1, iid); bytes(entry, 2, value);
    constexpr unsigned tables[] = {1, 2, 3, 29}; // InternedData fields.
    bytes(pending, tables[kind], entry);
    integer(message, iid_field, iid);
  }
  /* Transfers staged entries into the epoch dictionaries after their packets are written. */
  void commit() {
    for (std::size_t i = 0; i < added.dictionaries.size(); ++i) {
      known.dictionaries[i].ids.merge(added.dictionaries[i].ids);
      known.dictionaries[i].bytes += added.dictionaries[i].bytes;
    }
  }
};
/* Adds a string debug annotation, optionally bypassing value interning for unique counters. */
void annotation(std::string& event, PendingInterns& interns, const std::string& name,
                const std::string& value, bool intern_value = true) {
  std::string arg;
  interns.reference(arg, 1, 10, InternedStrings::AnnotationName, name);
  if (intern_value) interns.reference(arg, 17, 6, InternedStrings::Value, value);
  else bytes(arg, 6, value);
  bytes(event, 4, arg);
}
/* Emits exact hardware-cycle counts as signed-range integers or lossless decimal strings. */
void duration_annotation(std::string& event, PendingInterns& interns, __uint128_t cycles) {
  // Keep ordinary counts queryable as integers, and oversized counts lossless.
  if (cycles <= INT64_MAX) {
    std::string arg;
    interns.reference(arg, 1, 10, InternedStrings::AnnotationName, "duration_cycles");
    integer(arg, 3, static_cast<std::uint64_t>(cycles));
    bytes(event, 4, arg);
  } else {
    std::string value;
    do { value.push_back('0' + cycles % 10); cycles /= 10; } while (cycles);
    std::reverse(value.begin(), value.end());
    annotation(event, interns, "duration_cycles", value, false);
  }
}
/* Looks up a captured enum symbol, retaining hexadecimal for undeclared bit patterns. */
std::string enum_text(const Field& field, const FieldValue& value) {
  const auto code = value.unsigned_value();
  const auto symbol = std::find_if(field.symbols.begin(), field.symbols.end(),
      [&](const auto& entry) { return entry.first == code; });
  return symbol == field.symbols.end() ? value.hex() : symbol->second;
}
/* Projects non-instruction captures into typed scalars, enum names, or lossless numeric strings. */
void capture_annotation(std::string& event, PendingInterns& interns, const Field& field, const Node& node) {
  const auto value = capture_field(node, field);
  const auto& name = field.name;
  if (field.encoding == "enum") {
    annotation(event, interns, name, enum_text(field, value));
  } else if (field.encoding == "hex" || field.width > 64 ||
      (field.encoding == "unsigned" && value.unsigned_value() > INT64_MAX)) {
    annotation(event, interns, name, field.encoding == "hex" ? value.hex() : value.decimal());
  } else {
    std::string arg;
    interns.reference(arg, 1, 10, InternedStrings::AnnotationName, name);
    if (field.encoding == "bool") integer(arg, 2, value.unsigned_value());
    else if (field.encoding == "signed") integer(arg, 4, static_cast<std::uint64_t>(value.signed_value()));
    else integer(arg, 3, value.unsigned_value());
    bytes(event, 4, arg);
  }
}

/* Owns a decoder whose ISA parser outlives its disassembler; neither mutates the graph. */
struct RiscvDecoder {
  isa_parser_t isa;
  disassembler_t decoder;
  /* Creates a paired ISA parser and disassembler without instantiating a Spike simulator. */
  explicit RiscvDecoder(const std::string& name) : isa(name.c_str(), "MSU"), decoder(&isa, true) {}
};
/* Owns per-ISA decoders and a bounded instruction/PC formatting cache for one export. */
struct RiscvFormatting {
  std::map<std::string, std::unique_ptr<RiscvDecoder>> decoders;
  std::map<std::tuple<std::string, std::uint64_t, std::uint32_t, std::uint32_t>, std::string> cache;
  /* Validates each declared ISA and constructs its decoder before trace bytes are written. */
  void prepare(const std::string& isa) {
    if (!decoders.count(isa)) decoders.emplace(isa, std::make_unique<RiscvDecoder>(isa));
  }
  /* Disassembles captured instructions, resolves PC-relative targets with XLEN wrapping,
     and preserves unknown encodings as hexadecimal rather than inventing an opcode. */
  std::string render(const Field& field, const Node& node, const std::vector<Field>& fields) {
    const auto value = capture_field(node, field);
    const auto bits = static_cast<std::uint32_t>(value.unsigned_value());
    const auto pc_field = std::find_if(fields.begin(), fields.end(), [&](const Field& f) { return f.name == field.pc; });
    const auto pc = capture_field(node, *pc_field).unsigned_value();
    const auto key = std::make_tuple(field.isa, pc, bits, field.width);
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    insn_t instruction(bits);
    std::string result = "unknown";
    const auto length = instruction.length();
    if ((length == 2 && (bits >> 16) == 0) || (length == 4 && field.width == 32))
      result = decoders.at(field.isa)->decoder.disassemble(instruction);
    if (result == "unknown") result = value.hex();
    else {
      // Spike expresses branch/jump targets as a final 'pc +/- offset' operand.
      // Resolve it using the explicitly associated capture, with XLEN wrapping.
      const auto plus_pos = result.find("pc + ");
      const auto minus_pos = result.find("pc - ");
      const auto target_pos = plus_pos != std::string::npos ? plus_pos : minus_pos;
      if (target_pos != std::string::npos) {
        const bool subtract = result.at(target_pos + 3) == '-';
        const auto delta = std::stoull(result.substr(target_pos + 5), nullptr, 0);
        auto target = subtract ? pc - delta : pc + delta;
        if (field.isa.compare(0, 4, "rv32") == 0) target &= UINT32_MAX;
        std::ostringstream address; address << "0x" << std::hex << target;
        result.replace(target_pos, std::string::npos, address.str());
      }
      // Normalize alignment padding into a compact single-line argument.
      std::istringstream words(result); std::string word; result.clear();
      while (words >> word) { if (!result.empty()) result += ' '; result += word; }
    }
    if (cache.size() >= 4096) cache.clear();
    cache.emplace(key, result);
    return result;
  }
};

/* Maintains a persistent gzip dictionary with bounded scratch space independent of trace size. */
struct GzipEncoder {
  z_stream state{};
  /* Initializes one gzip-framed deflate stream whose dictionary survives batch boundaries. */
  GzipEncoder() {
    require(deflateInit2(&state, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                         Z_DEFAULT_STRATEGY) == Z_OK, "gzip initialization failed");
  }
  /* Releases compression resources; only explicit finish writes the gzip footer. */
  ~GzipEncoder() { deflateEnd(&state); }
  /* Compresses into bounded scratch space and checks both zlib and output-stream failures. */
  int pump(std::ostream& output, int mode) {
    std::array<unsigned char, 32768> buffer;
    state.next_out = buffer.data(); state.avail_out = buffer.size();
    const int result = deflate(&state, mode);
    require(result == Z_OK || result == Z_STREAM_END, "gzip compression failed");
    output.write(reinterpret_cast<const char*>(buffer.data()), buffer.size() - state.avail_out);
    require(bool(output), "Perfetto output write failed");
    return result;
  }
  /* Feeds bounded input chunks without per-cycle sync flushes or whole-trace buffering. */
  void write(std::ostream& output, const std::string& data) {
    if (data.empty()) return;
    for (std::size_t offset = 0; offset < data.size();) {
      const auto count = std::min<std::size_t>(data.size() - offset, 65536);
      state.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data() + offset));
      state.avail_in = static_cast<uInt>(count);
      while (state.avail_in) pump(output, Z_NO_FLUSH);
      offset += count;
    }
    // Keep deflate blocks open across batches. Perfetto requires the footer at
    // finish() before importing gzip, so per-cycle sync flushes buy no live view.
  }
  /* Drains the compressor through the final gzip footer, reporting output errors. */
  void finish(std::ostream& output) {
    state.next_in = nullptr; state.avail_in = 0;
    while (pump(output, Z_FINISH) != Z_STREAM_END) {}
  }
};
}

/* Owns one epoch's presentation state and stages batches before committing successful I/O;
   exact occurrence identities remain distinct even when display tracks are shared. */
struct PerfettoWriter::Impl {
  /* Retains an open interval's last observation, parents, and first cycle for exact duration. */
  struct StallRun {
    Ref last;
    Node node;
    std::set<Ref> parents;
    std::uint64_t first_cycle;
  };
  std::map<std::uint32_t, StallRun> stalls; // Track site -> open visual interval.
  std::ostream& output;
  Description description;
  TraceTiming timing;
  RiscvFormatting instructions;
  InternedStrings strings;
  std::vector<bool> can_parent;
  std::map<Ref, std::pair<std::uint64_t, std::uint64_t>> known; // flow identity, cycle
  std::optional<std::uint64_t> watermark;
  bool failed = false;
  bool finished = false;
  /* Keeps the owner and the current slice boundary. Only phased residents need
     their original captures again when the next slice opens. */
  struct ResidencyRun {
    Ref owner;
    std::uint64_t start_edge;
    std::optional<Node> captures;
  };
  std::map<std::uint32_t, ResidencyRun> residencies;
  std::map<std::uint32_t, InstanceValue> instances;
  std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> instance_tracks;
  std::unique_ptr<GzipEncoder> gzip;

  /* Checks descriptor/JSON agreement and ISA schemas, then emits deterministic track
     hierarchy and epoch metadata before accepting any occurrence batches. */
  Impl(std::ostream& out, const Manifest& manifest, TraceTiming clock, PerfettoCompression compression,
       const PerfettoTrackGroups& track_groups, const PerfettoTrackPaths& paths)
      : output(out), description(describe(parse(manifest.json), track_groups, paths)), timing(clock) {
    require(timing.clock_frequency_hz != 0, "positive clock frequency required");
    require(description.manifest.payload_widths == manifest.payload_widths &&
            description.manifest.dependencies == manifest.dependencies &&
            description.manifest.fields == manifest.fields &&
            description.manifest.residency_sites == manifest.residency_sites &&
            description.manifest.phased_sites == manifest.phased_sites &&
            description.manifest.instances == manifest.instances &&
            description.manifest.site_instances == manifest.site_instances, "manifest descriptor differs from JSON");
    for (const auto& fields : manifest.fields)
      for (const auto& field : fields)
        if (field.encoding == "riscv") instructions.prepare(field.isa);
    require(compression == PerfettoCompression::None || compression == PerfettoCompression::Gzip,
            "unsupported Perfetto compression");
    if (compression == PerfettoCompression::Gzip) gzip = std::make_unique<GzipEncoder>();
    can_parent.resize(description.sites.size(), false);
    for (const auto& edge : description.manifest.dependencies) can_parent[edge.first] = true;
    std::string stream, descriptor, p;
    // Run-wide metadata precedes every occurrence, including in empty/prefix traces.
    std::string metadata, metadata_packet;
    for (const auto& entry : std::vector<std::pair<std::string,std::uint64_t>>{
           {"rheg.clock_frequency_hz", timing.clock_frequency_hz}, {"rheg.epoch_id", timing.epoch_id}}) {
      std::string item;
      bytes(item, 1, entry.first); bytes(item, 2, std::to_string(entry.second));
      bytes(metadata, 2, item); // ChromeEventBundle.metadata / ChromeMetadata.string_value.
    }
    integer(metadata_packet, 10, 1); integer(metadata_packet, 13, 1); // Clear sequence state once.
    bytes(metadata_packet, 5, metadata); packet(stream, metadata_packet);
    const std::uint64_t root_track = description.sites.size() + 1;
    // Reserve site UUIDs even for observers; groups never alias event tracks.
    using GroupKey = std::pair<std::vector<std::uint32_t>, std::string>;
    std::map<GroupKey, std::uint64_t> groups;
    /* Selects scope ancestry when constructing distinct group UUIDs for each instance chain. */
    const auto scopes_for = [&](std::size_t i) {
      return manifest.site_instances.empty() ? std::vector<std::uint32_t>{} : manifest.site_instances.at(i);
    };
    std::vector<GroupKey> track_parents(description.sites.size());
    for (std::size_t i = 0; i < description.sites.size(); ++i) {
      if (description.track_sites[i] != i) continue;
      std::vector<std::uint32_t> scopes;
      auto remaining = description.track_displays[i].group;
      for (auto scope : scopes_for(i)) {
        const auto& under = description.instance_groups.at(scope);
        if (!under.empty()) {
          groups.emplace(GroupKey{scopes, under}, 0);
          // The event identity may already include the enclosing facility.
          if (remaining == under) remaining.clear();
          else if (remaining.rfind(under + "/", 0) == 0) remaining.erase(0, under.size() + 1);
        }
        scopes.push_back(scope);
        groups.emplace(GroupKey{scopes, ""}, 0);
      }
      track_parents[i] = {scopes, remaining};
      for (auto path = remaining; !path.empty(); path = parent_path(path))
        groups.emplace(GroupKey{scopes, path}, 0);
    }
    auto next_track = root_track;
    for (auto& entry : groups) entry.second = ++next_track;
    integer(descriptor, 1, root_track);
    bytes(descriptor, 2, description.top);
    // A custom group honors child_ordering; process/thread tracks ignore it.
    integer(descriptor, 11, 1); // TrackDescriptor.child_ordering = LEXICOGRAPHIC.
    integer(descriptor, 15, 2); // SIBLING_MERGE_BEHAVIOR_NONE.
    bytes(p, 60, descriptor); packet(stream, p);
    // Lexical prefix order emits parents before children, independently of site order.
    for (const auto& [key, uuid] : groups) {
      const auto& [scopes, path] = key;
      const auto parent = path.empty() ? description.instance_groups.at(scopes.back()) : parent_path(path);
      auto parent_scopes = scopes;
      if (path.empty()) parent_scopes.pop_back();
      const auto parent_uuid = parent.empty() && parent_scopes.empty() ? root_track : groups.at({parent_scopes, parent});
      std::string group, pkt;
      integer(group, 1, uuid); integer(group, 5, parent_uuid);
      bytes(group, 2, path.empty() ? manifest.instances.at(scopes.back()).label : path.substr(parent.empty() ? 0 : parent.size() + 1));
      if (path.empty()) instance_tracks.emplace(scopes.back(), std::make_pair(uuid, parent_uuid));
      integer(group, 11, 1); integer(group, 15, 2);
      bytes(pkt, 60, group); packet(stream, pkt);
    }
    /* Builds complete per-site display metadata, preserving original identities on shared tracks. */
    const auto site_description = [&](std::size_t i) {
      Json site = {{"site", i}, {"site_id", description.sites[i].id}, {"label", description.sites[i].label},
                   {"source_location", description.sites[i].source},
                   {"payload_width", description.manifest.payload_widths[i]}};
      site["kind"] = description.sites[i].kind;
      if (manifest.phased_sites.count(i)) site["phased"] = true;
      if (!manifest.site_instances.empty()) site["instances"] = manifest.site_instances[i];
      if (description.gaps.count(i)) site["ancestry_gaps"] = description.gaps.at(i);
      if (description.sites[i].kind == "stall") site["observation_of"] = description.sites[i].observation_of;
      if (!description.manifest.fields.empty()) {
        site["fields"] = Json::array();
        for (const auto& field : description.manifest.fields[i]) {
          Json capture = {{"name",field.name}, {"width",field.width},
                          {"offset",field.offset}, {"encoding",field.encoding}};
          if (field.encoding == "riscv") { capture["isa"] = field.isa; capture["pc"] = field.pc; }
          if (field.encoding == "enum") {
            capture["symbols"] = Json::array();
            for (const auto& symbol : field.symbols)
              capture["symbols"].push_back({{"value",std::to_string(symbol.first)}, {"name",symbol.second}});
          }
          if (field.label) capture["label"] = true;
          site["fields"].push_back(std::move(capture));
        }
      }
      return site;
    };
    for (std::size_t i = 0; i < description.sites.size(); ++i) {
      if (description.track_sites[i] != i) continue;
      std::string track, pkt;
      const auto& display = description.track_displays[i];
      const auto& parent = track_parents[i];
      integer(track, 1, i + 1); integer(track, 5, parent.first.empty() && parent.second.empty() ? root_track : groups.at(parent));
      bytes(track, 2, display.track_name); integer(track, 15, 2);
      auto site = site_description(i);
      if (description.grouped_tracks.count(i)) {
        // No representative schema: every original transfer and observer keeps
        // its own identity, fields, and ancestry gaps in static metadata.
        site = {{"label", display.label}, {"sites", Json::array()}};
        for (std::size_t j = 0; j < description.sites.size(); ++j)
          if (description.track_sites[j] == i) site["sites"].push_back(site_description(j));
      } else if (description.shared_tracks[i]) {
        site["observations"] = Json::array();
        for (std::size_t j = 0; j < description.sites.size(); ++j)
          if (j != i && description.track_sites[j] == i)
            site["observations"].push_back(site_description(j));
      }
      bytes(track, 14, site.dump(2)); // TrackDescriptor has description, not arbitrary annotations.
      bytes(pkt, 60, track); packet(stream, pkt);
    }
    flush(stream);
  }
  /* Writes staged bytes, optionally through gzip, and permanently poisons the writer on I/O failure. */
  void flush(const std::string& data) {
    require(!failed, "Perfetto output previously failed");
    require(data.size() <= static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()), "Perfetto batch too large");
    try {
      if (gzip) gzip->write(output, data);
      else output.write(data.data(), static_cast<std::streamsize>(data.size()));
      output.flush();
      require(bool(output), "Perfetto output write failed");
    } catch (...) { failed = true; throw; }
  }
  /* Closes observed stall intervals and finalizes output idempotently; unfinished residency
     owners stay open because end of simulation is not a hardware release. */
  void finish() {
    require(!failed, "Perfetto output previously failed");
    if (finished) return;
    try {
      PendingInterns interns(strings);
      std::string stream;
      close_stalls(stream, interns, stalls, [](const StallRun&) { return true; });
      // Do not invent a hardware release at end of simulation. A residency
      // without an end remains an incomplete Perfetto slice (duration -1).
      flush(stream);
      interns.commit();
      if (gzip) gzip->finish(output);
      output.flush();
      require(bool(output), "Perfetto output write failed");
      finished = true;
    } catch (...) { failed = true; throw; }
  }
  /* Quantizes each cycle boundary independently to nanoseconds, rejecting signed-64-bit overflow. */
  std::uint64_t timestamp(__uint128_t cycle) const {
    const auto ns = cycle * 1000000000 / timing.clock_frequency_hz;
    require(ns <= INT64_MAX, "Perfetto timestamp overflow");
    return static_cast<std::uint64_t>(ns);
  }
  /* Emits a timed TrackEvent and any newly referenced intern definitions on sequence one. */
  void event(std::string& stream, PendingInterns& interns, Ref ref, __uint128_t cycle, std::string fields) const {
    integer(fields, 11, std::uint64_t(description.track_sites[ref.site]) + 1);
    std::string pkt;
    integer(pkt, 8, timestamp(cycle)); integer(pkt, 58, 6); // Synthetic BOOTTIME ns.
    integer(pkt, 10, 1); integer(pkt, 13, 2); // Needs incremental state on sequence 1.
    if (!interns.pending.empty()) { bytes(pkt, 12, interns.pending); interns.pending.clear(); }
    bytes(pkt, 11, fields); packet(stream, pkt);
  }
  /* Emits legacy non-closing flow endpoints so exact lineage supports joins and delayed fanout. */
  void flow(std::string& stream, PendingInterns& interns, Ref ref, __uint128_t cycle, char phase, std::uint64_t id) const {
    std::string fields, legacy;
    interns.reference(fields, 10, 23, InternedStrings::Name, "dependency");
    interns.reference(fields, 3, 22, InternedStrings::Category, "rhodium.flow");
    integer(legacy, 2, phase); integer(legacy, 6, id); integer(legacy, 12, 1);
    bytes(fields, 6, legacy); event(stream, interns, ref, cycle, fields);
  }
  /* Formats any occurrence slice, optionally substituting a later phase for
     the immutable phase captured at admission. */
  std::string slice_begin(PendingInterns& interns, Ref ref, const Node& node,
                          std::optional<std::uint64_t> phase = {}) {
    std::string fields, mnemonic, selected_label;
    integer(fields, 9, 1);
    std::size_t instruction_count = 0;
    interns.reference(fields, 3, 22, InternedStrings::Category, "rhodium.event");
    annotation(fields, interns, "sequence", std::to_string(ref.sequence), false);
    annotation(fields, interns, "cycle", std::to_string(node.cycle), false);
    if (node.ancestry_unknown) annotation(fields, interns, "ancestry_unknown", "true", true);
    if (!description.manifest.fields.empty()) {
      for (const auto& field : description.manifest.fields[ref.site]) {
        if (phase && field.name == "phase") {
          FieldValue value{field.width, field.encoding, {static_cast<std::uint32_t>(*phase)}};
          if (field.width > 32) value.words.push_back(static_cast<std::uint32_t>(*phase >> 32));
          selected_label = enum_text(field, value);
          annotation(fields, interns, field.name, selected_label);
        } else if (field.encoding == "riscv") {
          const auto assembly = instructions.render(field, node, description.manifest.fields[ref.site]);
          annotation(fields, interns, field.name, assembly);
          mnemonic = assembly.substr(0, assembly.find(' '));
          ++instruction_count;
        } else {
          capture_annotation(fields, interns, field, node);
          if (field.label) selected_label = enum_text(field, capture_field(node, field));
        }
      }
    } else {
      std::vector<std::uint32_t> words;
      for (auto word : node.words) words.push_back(word.second);
      annotation(fields, interns, "payload_words_lsw_first", Json(words).dump());
    }
    const auto& site_label = description.sites[ref.site].track_name;
    const auto separator = site_label.rfind('.');
    const auto default_name = separator != std::string::npos && separator + 1 < site_label.size()
        ? site_label.substr(separator + 1) : site_label;
    interns.reference(fields, 10, 23, InternedStrings::Name,
                      description.sites[ref.site].kind == "stall" ? "stall" :
                      !selected_label.empty() ? selected_label :
                      instruction_count == 1 ? mnemonic : default_name);
    return fields;
  }
  /* Closes selected stall runs in deterministic end-cycle/track order, retaining exact cycle counts. */
  template<class Predicate>
  void close_stalls(std::string& stream, PendingInterns& interns,
                    std::map<std::uint32_t, StallRun>& runs, Predicate should_close) const {
    std::set<std::pair<std::uint64_t, std::uint32_t>> endings;
    for (const auto& [track, run] : runs)
      if (should_close(run)) endings.emplace(run.node.cycle, track);
    for (const auto& [cycle, track] : endings) {
      const auto& run = runs.at(track);
      std::string fields;
      integer(fields, 9, 2);
      duration_annotation(fields, interns, static_cast<__uint128_t>(cycle) - run.first_cycle + 1);
      event(stream, interns, run.last, static_cast<__uint128_t>(cycle) + 1, fields);
      runs.erase(track);
    }
  }
  /* Validates a settled delta, topologically orders same-cycle lineage, and stages interval,
     identity, and intern state; commits only after writing the complete staged batch. */
  void write(const CycleBatch& batch) {
    require(!failed, "Perfetto output previously failed");
    require(!finished, "Perfetto writer already finished");
    require(!watermark || batch.cycle > *watermark, "cycle watermark must increase");
    auto next_instances = instances;
    for (const auto& [scope, value] : batch.instances) {
      require(scope < description.manifest.instances.size() && !next_instances.count(scope), "duplicate or unknown instance registration");
      const auto width = description.manifest.instances[scope].width;
      require(width == 64 || value.value < (std::uint64_t(1) << width), "instance identity out of range");
      require(value.cycle <= batch.cycle && (!watermark || value.cycle > *watermark), "instance outside unfinished cycle interval");
      next_instances.emplace(scope, value);
    }
    std::map<Ref, std::set<Ref>> parents, children;
    std::map<Ref, std::size_t> indegree;
    std::set<std::pair<std::uint32_t, std::uint64_t>> occupied;
    for (const auto& [ref, node] : batch.nodes) {
      require(!known.count(ref) && ref.site < description.sites.size(), "duplicate or unknown event node");
      if (!description.manifest.site_instances.empty())
        for (auto scope : description.manifest.site_instances[ref.site])
          require(next_instances.count(scope) && next_instances.at(scope).cycle <= node.cycle, "event precedes instance registration");
      const auto track = description.track_sites[ref.site];
      require(!description.shared_tracks[track] || occupied.emplace(track, node.cycle).second,
              "multiple occurrences on a shared track in one cycle");
      require(node.cycle <= batch.cycle && (!watermark || node.cycle > *watermark), "node outside unfinished cycle interval");
      require(node.present && node.width == description.manifest.payload_widths[ref.site], "incomplete node or payload width mismatch");
      require(!node.end_cycle || (batch.ends.count(ref) && batch.ends.at(ref) == *node.end_cycle),
              "node end must have a matching residency update");
      require(node.words.size() == (std::uint64_t(node.width) + 31) / 32, "incomplete payload");
      for (std::size_t i = 0; i < node.words.size(); ++i) require(node.words.count(i), "missing payload word");
      require(!(node.width % 32) || !(node.words.rbegin()->second >> (node.width % 32)), "nonzero payload padding");
      indegree[ref] = 0;
      timestamp(node.cycle);
      timestamp(static_cast<__uint128_t>(node.cycle) + 1);
    }
    for (const auto& [parent, child] : batch.edges) {
      require(batch.nodes.count(child) && (batch.nodes.count(parent) || known.count(parent)), "missing edge endpoint or child already streamed");
      require(description.manifest.dependencies.count({parent.site, child.site}), "edge not permitted by manifest");
      const auto cycle = batch.nodes.count(parent) ? batch.nodes.at(parent).cycle : known.at(parent).second;
      require(cycle <= batch.nodes.at(child).cycle, "parent occurs after child");
      parents[child].insert(parent);
      if (batch.nodes.count(parent)) { children[parent].insert(child); ++indegree[child]; }
    }
    std::set<std::pair<std::uint64_t, Ref>> ready;
    for (const auto& [ref, degree] : indegree) if (!degree) ready.emplace(batch.nodes.at(ref).cycle, ref);
    std::vector<Ref> order;
    while (!ready.empty()) {
      const auto ref = ready.begin()->second; ready.erase(ready.begin()); order.push_back(ref);
      for (auto child : children[ref]) if (!--indegree[child]) ready.emplace(batch.nodes.at(child).cycle, child);
    }
    require(order.size() == batch.nodes.size(), "cyclic same-cycle dependencies");
    /* Close the previous phase before release or replacement at the same hardware cycle. */
    enum class ActionKind { Phase, End, Instance, Begin };
    struct Action { Ref ref; std::uint64_t cycle; ActionKind kind; std::uint64_t value = 0; };
    std::vector<Action> actions;
    for (const auto& [scope, value] : batch.instances) actions.push_back({{scope, 0}, value.cycle, ActionKind::Instance});
    for (auto ref : order) actions.push_back({ref, batch.nodes.at(ref).cycle, ActionKind::Begin});
    for (const auto& [ref, end] : batch.ends) {
      require(ref.site < description.sites.size() && description.manifest.residency_sites.count(ref.site), "end requires residency site");
      require(batch.nodes.count(ref) || known.count(ref), "residency end has no begin");
      const auto begin = batch.nodes.count(ref) ? batch.nodes.at(ref).cycle : known.at(ref).second;
      require(end > begin && end <= batch.cycle && (!watermark || end > *watermark), "invalid residency end cycle");
      timestamp(static_cast<__uint128_t>(end) + 1);
      actions.push_back({ref, end, ActionKind::End});
    }
    for (const auto& [ref, changes] : batch.phases) {
      const auto* field = description.manifest.phase_field(ref.site);
      require(field, "phase requires phased residency site");
      for (const auto& [cycle, value] : changes) {
        require(field->width == 64 || value < (std::uint64_t(1) << field->width), "invalid residency phase value");
        require(cycle <= batch.cycle && (!watermark || cycle > *watermark), "phase outside unfinished cycle interval");
        actions.push_back({ref, cycle, ActionKind::Phase, value});
      }
    }
    std::stable_sort(actions.begin(), actions.end(), [](const Action& a, const Action& b) {
      if (a.cycle != b.cycle) return a.cycle < b.cycle;
      return a.kind < b.kind;
    });
    std::map<Ref, std::pair<std::uint64_t, std::uint64_t>> additions;
    PendingInterns interns(strings);
    std::string stream;
    auto next_stalls = stalls; // Commit interval state only after successful I/O.
    auto next_residencies = residencies;
    std::optional<std::uint64_t> group_cycle;
    for (const auto& action : actions) {
      const auto ref = action.ref;
      if (!group_cycle || *group_cycle != action.cycle) {
        group_cycle = action.cycle;
        // Decide continuations for the whole cycle before emitting any begins.
        // This preserves packet/intern order across live and snapshot batches.
        close_stalls(stream, interns, next_stalls, [&](const StallRun& run) {
          if (run.last.sequence == UINT64_MAX) return true;
          const auto next = batch.nodes.find({run.last.site, run.last.sequence + 1});
          return next == batch.nodes.end() ||
                 next->second.cycle != action.cycle ||
                 static_cast<__uint128_t>(run.node.cycle) + 1 != action.cycle ||
                 next->second.words != run.node.words ||
                 next->second.ancestry_unknown != run.node.ancestry_unknown ||
                 !std::equal(parents[next->first].begin(), parents[next->first].end(),
                             run.parents.begin(), run.parents.end(), [](Ref a, Ref b) {
                               return a.site == b.site && a.sequence == b.sequence;
                             });
        });
      }
      if (action.kind == ActionKind::Instance) {
        const auto& scope = description.manifest.instances.at(ref.site);
        const auto [uuid, parent] = instance_tracks.at(ref.site);
        std::string descriptor, pkt;
        integer(descriptor, 1, uuid); integer(descriptor, 5, parent);
        bytes(descriptor, 2, scope.label + "[" + std::to_string(next_instances.at(ref.site).value) + "]");
        bytes(descriptor, 14, Json{{"instance_path", scope.id}, {"label", scope.label}, {"value", std::to_string(next_instances.at(ref.site).value)}}.dump());
        integer(descriptor, 11, 1); integer(descriptor, 15, 2);
        bytes(pkt, 60, descriptor); packet(stream, pkt);
        continue;
      }
      const auto track = description.track_sites[ref.site];
      if (action.kind == ActionKind::End || action.kind == ActionKind::Phase) {
        const auto resident = next_residencies.find(track);
        require(resident != next_residencies.end() && resident->second.owner.site == ref.site && resident->second.owner.sequence == ref.sequence,
                action.kind == ActionKind::End ? "residency end does not match active owner" : "residency phase does not match active owner");
        auto& run = resident->second;
        const bool phase = action.kind == ActionKind::Phase;
        require(action.cycle > run.start_edge && (!phase || (run.captures && action.cycle - run.start_edge > 1)),
                "invalid residency phase or end boundary");
        const auto end_edge = action.cycle - (phase ? 1 : 0);
        std::string fields;
        integer(fields, 9, 2);
        duration_annotation(fields, interns, end_edge - run.start_edge);
        event(stream, interns, ref, static_cast<__uint128_t>(end_edge) + 1, fields);
        if (phase) {
          event(stream, interns, ref, action.cycle, slice_begin(interns, ref, *run.captures, action.value));
          run.start_edge = end_edge;
        } else next_residencies.erase(resident);
        continue;
      }
      const auto& node = batch.nodes.at(ref);
      require(!next_residencies.count(track), "overlapping residency owners on track");
      require(known.size() < UINT64_MAX - additions.size(), "flow identity exhaustion");
      const auto id = known.size() + additions.size() + 1;
      additions.emplace(ref, std::make_pair(id, node.cycle));
      const bool stall = description.sites[ref.site].kind == "stall";
      if (stall && next_stalls.count(track)) {
        auto& run = next_stalls.at(track);
        run.last = ref; run.node.cycle = node.cycle;
        continue;
      }
      // A capture edge writes the owner register; the next sampled cycle first
      // observes that descriptor. Keep the graph's admission cycle unchanged.
      const auto display_cycle = static_cast<__uint128_t>(node.cycle) +
          (description.sites[ref.site].kind == "residency" ? 1 : 0);
      event(stream, interns, ref, display_cycle, slice_begin(interns, ref, node));
      for (auto parent : parents[ref]) {
        const auto identity = additions.count(parent) ? additions.at(parent).first : known.at(parent).first;
        flow(stream, interns, ref, display_cycle, 'f', identity);
      }
      if (can_parent[ref.site]) flow(stream, interns, ref, display_cycle, 's', id);
      if (stall) next_stalls.emplace(track, StallRun{ref, node, parents[ref], node.cycle});
      else if (description.sites[ref.site].kind == "residency") {
        next_residencies.emplace(track, ResidencyRun{ref, node.cycle,
            description.manifest.phased_sites.count(ref.site) ? std::optional<Node>(node) : std::nullopt});
      }
      else {
        std::string fields;
        integer(fields, 9, 2);
        event(stream, interns, ref, static_cast<__uint128_t>(node.cycle) + 1, fields);
      }
    }
    close_stalls(stream, interns, next_stalls, [&](const StallRun& run) { return run.node.cycle < batch.cycle; });
    flush(stream);
    interns.commit();
    stalls.swap(next_stalls);
    residencies.swap(next_residencies);
    instances.swap(next_instances);
    known.merge(additions); // Transfer already allocated nodes after successful I/O.
    watermark = batch.cycle;
  }
};
/* Constructs the epoch encoder while retaining the caller-owned output stream by reference. */
PerfettoWriter::PerfettoWriter(std::ostream& output, const Manifest& manifest, TraceTiming timing,
                               PerfettoCompression compression, const PerfettoTrackGroups& track_groups,
                               const PerfettoTrackPaths& paths)
    : impl_(std::make_unique<Impl>(output, manifest, timing, compression, track_groups, paths)) {}
/* Releases encoder resources without implicitly finalizing or hiding output failures. */
PerfettoWriter::~PerfettoWriter() = default;
/* Forwards one settled delta to the validated epoch encoder. */
void PerfettoWriter::write(const CycleBatch& batch) { impl_->write(batch); }
/* Explicitly completes pending display intervals and output framing. */
void PerfettoWriter::finish() { impl_->finish(); }

/* Parses strict track overrides, checking labels and unique exact site memberships. */
PerfettoTrackGroups read_perfetto_track_groups(std::istream& input) {
  const auto json = parse(input);
  format(json, "rheg-perfetto-tracks");
  require(json.size() == 2 && json.at("tracks").is_array(), "invalid track group configuration");
  PerfettoTrackGroups groups;
  std::set<std::string> sites;
  for (const auto& group : json.at("tracks")) {
    require(group.is_object() && group.size() == 2 && group.at("sites").is_array(), "invalid track group");
    groups.push_back({group.at("label").get<std::string>(), group.at("sites").get<std::vector<std::string>>()});
    require(groups.back().sites.size() >= 2, "track group requires at least two transfer sites");
    Site display{}; display_path(display, groups.back().label);
    for (const auto& id : groups.back().sites)
      require(!id.empty() && sites.insert(id).second, "empty or duplicate track group site");
  }
  return groups;
}

/* Reconstructs a timed saved graph through collector callbacks, then returns its validated snapshot. */
Snapshot read_event_trace(std::istream& input) {
  const auto json = parse(input);
  format(json, "rhodium-event-trace");
  const auto description = describe(json.at("manifest"));
  const auto& timing = json.at("timing");
  require(timing.at("origin") == "cycle-zero", "unsupported timing origin");
  Graph graph;
  graph.bind_manifest(description.manifest);
  graph.bind_timing({number(timing.at("clock_frequency_hz")), number(timing.at("epoch_id"))});
  if (json.contains("instances")) {
    require(json.at("instances").is_array(), "instance registrations must be an array");
    for (const auto& item : json.at("instances"))
      graph.record_instance(number(item.at("scope"), UINT32_MAX), number(item.at("value")), number(item.at("cycle")));
  }
  const auto& occurrences = json.at("occurrences");
  format(occurrences, "rhodium-event-occurrences");
  require(occurrences.at("nodes").is_array() && occurrences.at("edges").is_array(), "nodes/edges must be arrays");
  for (const auto& node : occurrences.at("nodes")) {
    Ref ref{static_cast<std::uint32_t>(number(node.at("site"), UINT32_MAX)), number(node.at("sequence"))};
    graph.record_node(ref, number(node.at("cycle")), number(node.at("width"), UINT32_MAX));
    if (node.contains("end_cycle")) graph.record_end(ref, number(node.at("end_cycle")));
    if (node.contains("ancestry_unknown")) {
      require(node.at("ancestry_unknown").is_boolean(), "ancestry_unknown must be boolean");
      if (node.at("ancestry_unknown").get<bool>()) graph.record_unknown(ref);
    }
    require(node.at("words").is_array() && node.at("words").size() <= UINT32_MAX, "invalid payload words");
    std::uint32_t index = 0;
    for (const auto& word : node.at("words")) graph.record_payload(ref, index++, number(word, UINT32_MAX));
  }
  for (const auto& edge : occurrences.at("edges")) graph.record_edge(ref(edge.at("parent")), ref(edge.at("child")));
  if (occurrences.contains("phases")) {
    require(occurrences.at("phases").is_array(), "residency phases must be an array");
    for (const auto& item : occurrences.at("phases")) {
      Ref owner{static_cast<std::uint32_t>(number(item.at("site"), UINT32_MAX)), number(item.at("sequence"))};
      graph.record_phase(owner, number(item.at("cycle")), number(item.at("value")));
    }
  }
  return graph.snapshot();
}
/* Replays a snapshot as one complete delta through the same encoder used for live batches. */
void write_perfetto(std::ostream& output, const Snapshot& snapshot, PerfettoCompression compression,
                    const PerfettoTrackGroups& track_groups, const PerfettoTrackPaths& paths) {
  require(snapshot.timing().has_value(), "Perfetto export requires timing");
  CycleBatch batch{0, snapshot.nodes(), snapshot.edges()};
  batch.instances = snapshot.instances();
  batch.phases = snapshot.phases();
  for (const auto& [ref, changes] : batch.phases)
    if (!changes.empty()) batch.cycle = std::max(batch.cycle, changes.rbegin()->first);
  for (const auto& [scope, value] : batch.instances) batch.cycle = std::max(batch.cycle, value.cycle);
  for (const auto& entry : batch.nodes) batch.cycle = std::max(batch.cycle, entry.second.cycle);
  for (const auto& [ref, node] : batch.nodes) if (node.end_cycle) {
    batch.ends.emplace(ref, *node.end_cycle);
    batch.cycle = std::max(batch.cycle, *node.end_cycle);
  }
  PerfettoWriter writer(output, snapshot.manifest(), *snapshot.timing(), compression, track_groups, paths);
  writer.write(batch);
  writer.finish();
}
}
