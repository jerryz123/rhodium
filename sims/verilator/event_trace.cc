// Streams settled simulation event cycles using the descriptor generated alongside RTL.
// SPDX-License-Identifier: Apache-2.0
#include "rheg_perfetto.h"
#include "event_trace.h"
#include "soc_events.h"
#ifdef RHODIUM_RV3WIDE_TRACE_LAYOUT
#include "rv3wide-trace-layout.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
std::ofstream output;
std::unique_ptr<rheg::PerfettoWriter> writer;
template <typename F> int checked(F action) {
  try { action(); return 0; }
  catch (const std::exception& error) {
    std::fprintf(stderr, "RHEG: %s\n", error.what());
    return 1;
  }
}
}

namespace rhodium::simulation {
int open_event_trace(const char* path) noexcept {
  return checked([&] {
    if (writer) throw std::runtime_error("trace already open");
    output.open(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("cannot open trace output");
    auto& graph = rheg::graph();
    graph.bind_manifest(rheg_generated::manifest());
    graph.bind_timing({rheg_generated::clock_frequency_hz, 0});
    const auto header = graph.begin_stream();
    const std::string_view name(path);
    const auto compression = name.size() >= 3 && name.substr(name.size() - 3) == ".gz"
        ? rheg::PerfettoCompression::Gzip : rheg::PerfettoCompression::None;
    rheg::PerfettoTrackGroups groups;
    if (const char* path = std::getenv("RHEG_PERFETTO_TRACKS")) {
      std::ifstream config(path);
      if (!config) throw std::runtime_error("cannot open track group configuration");
      groups = rheg::read_perfetto_track_groups(config);
    }
#ifdef RHODIUM_RV3WIDE_TRACE_LAYOUT
    const auto& paths = rv3wide_trace_paths;
#else
    const rheg::PerfettoTrackPaths paths;
#endif
    writer = std::make_unique<rheg::PerfettoWriter>(output, header.manifest(), *header.timing(), compression, groups, paths);
  });
}

int export_event_cycle(std::uint64_t cycle) noexcept {
  return checked([&] {
    if (!writer) throw std::runtime_error("trace is not open");
    writer->write(rheg::graph().finish_cycle(cycle));
  });
}

int close_event_trace() noexcept {
  return checked([&] {
    if (!writer) throw std::runtime_error("trace is not open");
    rheg::graph().end_stream();
    writer->finish();
    writer.reset();
    output.close();
    if (!output) throw std::runtime_error("trace close failed");
  });
}
}
