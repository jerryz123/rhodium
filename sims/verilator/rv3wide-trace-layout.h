/* Organizes RV3Wide banked L1D Perfetto lanes without changing event identities. */
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "rheg_perfetto.h"

namespace rhodium::simulation {
inline const rheg::PerfettoTrackPaths rv3wide_trace_paths{
    {"dcache/demand.access",    "dcache/request/access"},
    {"dcache/demand.hit",       "dcache/request/direct-hit"},
    {"dcache/service.lookup",   "dcache/request/service-lookup"},
    {"dcache/service.resolve",  "dcache/request/service-resolve"},
    {"dcache/replay.hit",       "dcache/request/replay-hit"},
    {"dcache/row.hit",          "dcache/request/bypass-hit"},
    {"dcache/demand.tags",      "dcache/arrays/tags/demand"},
    {"dcache/arrays.tags",      "dcache/arrays/tags/service"},
    {"dcache/snoop.tags",       "dcache/arrays/tags/snoop"},
    {"dcache/install.tags",     "dcache/arrays/tags/install"},
    {"dcache/demand.data",      "dcache/arrays/data/demand"},
    {"dcache/arrays.data",      "dcache/arrays/data/service"},
    {"dcache/snoop.data",       "dcache/arrays/data/snoop"},
    {"dcache/store.data",       "dcache/arrays/data/store"},
    {"dcache/victim.data",      "dcache/arrays/data/victim"},
    {"dcache/refill.data",      "dcache/arrays/data/refill"},
    {"dcache/prefetch",         "dcache/background/software-hint"},
    {"dcache/prefetch.offer",   "dcache/background/prefetch/offer"},
    {"dcache/prefetch.probe",   "dcache/background/prefetch/probe"},
    {"dcache/prefetch.acquire", "dcache/background/prefetch/acquire"},
};
}
