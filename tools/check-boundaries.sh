#!/usr/bin/env bash
# Enforces Rhodium source conventions, package imports, and standard/base profile composition.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

repo_dir="$(cd "$(dirname "$0")/.." && pwd)"
cd "$repo_dir"

search_sources() {
  local pattern="$1"
  shift
  if command -v rg >/dev/null 2>&1; then
    rg -n "$pattern" "$@" --glob '*.rhm' --glob '*.rhdl' --glob '*.rspl' --glob '*.rkt' --glob '!**/tests/**'
  else
    find "$@" -type f \( -name '*.rhm' -o -name '*.rhdl' -o -name '*.rspl' -o -name '*.rkt' \) \
      ! -path '*/tests/*' \
      -exec grep -nHE "$pattern" {} +
  fi
}

search_test_sources() {
  local pattern="$1"
  shift
  if command -v rg >/dev/null 2>&1; then
    rg -n "$pattern" "$@" --glob '*.rhm' --glob '*.rhdl' --glob '*.rspl' --glob '*.rkt'
  else
    find "$@" -type f \( -name '*.rhm' -o -name '*.rhdl' -o -name '*.rspl' -o -name '*.rkt' \) \
      -exec grep -nHE "$pattern" {} +
  fi
}

fail_matches() {
  local description="$1"
  local pattern="$2"
  local directory="$3"
  local matches
  matches="$(search_sources "$pattern" "$directory" || true)"
  if [[ -n "$matches" ]]; then
    echo "$description" >&2
    echo "$matches" >&2
    exit 1
  fi
}

fail_test_matches() {
  local description="$1"
  local pattern="$2"
  local directory="$3"
  local matches
  matches="$(search_test_sources "$pattern" "$directory" || true)"
  if [[ -n "$matches" ]]; then
    echo "$description" >&2
    echo "$matches" >&2
    exit 1
  fi
}

fail_matches "core must not import compilation, lowering, analysis, frontend, backend, or formal modules" \
  '^[[:space:]]+"[^"]*(compile|lowering|analysis|frontend|backend|formal)/' rhodium/core
fail_matches "analysis must not import lowering, frontend, backend, formal, or libraries" \
  '^[[:space:]]+"[^"]*(lowering|frontend|backend|formal|std)/' rhodium/analysis
fail_matches "clock-analysis implementation must not import compilation" \
  '^[[:space:]]+"[^"]*compile/' rhodium/analysis/clocking
fail_matches "portable lowering must depend only on core and other lowering modules" \
  '^[[:space:]]+"[^"]*(compile|analysis|frontend|backend|formal|std|event|diagram)/' rhodium/lowering
fail_matches "compilation must not import backends, frontend, analysis, or domain libraries" \
  '^[[:space:]]+"[^"]*(backend|frontend|analysis|formal|std|flow|event|diagram)/' rhodium/compile
fail_matches "pure host support must remain dependency-neutral" \
  '^[[:space:]]*(import[[:space:]]+)?(lib\()?"[^"]*(rhodium/|flow/|noc/|riscv/|chi/|rfpl/|cores/)' support
for library in chi flow rhodium/std; do
  fail_matches "library RTL and contracts must not import examples or test fixtures" \
    '^[[:space:]]*(import[[:space:]]+)?(lib\()?"([^"]*/)?(examples|tests)/' "$library"
done
fail_matches "generic RSPECL must not import application protocols or example contracts" \
  '^[[:space:]]*(import[[:space:]]+)?(lib\()?"([^"]*/)?(flow|chi|examples)/' rspecl
fail_matches "frontend must not import compilation, backend, or formal modules" \
  '^[[:space:]]+"[^"]*(compile|backend|formal)/' rhodium/frontend
fail_matches "frontend must not import the clock-analysis compile target" \
  '^[[:space:]]+"[^"]*analysis/clocking\.rhm"' rhodium/frontend
fail_matches "frontend must not import the optional standard library" \
  '^[[:space:]]+"[^"]*std/' rhodium/frontend
fail_matches "backend must not import lowering, frontend, or formal modules" \
  '^[[:space:]]+"[^"]*(lowering|frontend|formal)/' rhodium/backend
fail_matches "direct SystemVerilog must remain independent of CIRCT" \
  '^[[:space:]]+(lib\()?"[^"]*circt' rhodium/backend/verilog.rhm
fail_matches "the SystemVerilog target must remain independent of CIRCT" \
  '^[[:space:]]+(lib\()?"[^"]*circt' rhodium/backend/verilog-target.rhm
fail_matches "rsim scheduling and emission must depend only on core and local implementation" \
  '^[[:space:]]+"[^"]*(compile/|lowering/|analysis/|verilog|circt)' rhodium/backend/rsim
fail_matches "concrete emitters must not import compilation" \
  '^[[:space:]]+"[^"]*compile/' rhodium/backend/verilog.rhm
fail_matches "formal engine must not import lowering, frontend, backend, or standard-library modules" \
  '(compile/|lowering/|frontend/|backend/|std/)' rhodium/formal
fail_test_matches "keep RSPECL and design-specific proof regressions with their owners" \
  '"([^"]*/)?(rspecl|examples/formal|flow|chi)/' rhodium/formal/tests
fail_matches "diagram tooling must not import backend, formal, or standard-library modules" \
  '(backend/|formal/|std/)' rhodium/diagram
fail_matches "core must not import optional diagram tooling" \
  '^[[:space:]]+"[^"]*diagram/' rhodium/core
fail_matches "core must not import optional event tooling" \
  '^[[:space:]]+"[^"]*event/' rhodium/core
fail_matches "frontend must not import optional diagram tooling" \
  '^[[:space:]]+"[^"]*diagram/' rhodium/frontend
fail_matches "frontend must not import optional event tooling" \
  '^[[:space:]]+"[^"]*event/' rhodium/frontend
for package in core lowering compile frontend backend; do
  fail_matches "$package must not import optional statistics tooling" \
    '^[[:space:]]+"[^"]*statistics/' "rhodium/$package"
done
fail_matches "statistics tooling must remain independent of backends and simulator runtimes" \
  '^[[:space:]]+"[^"]*(backend|formal|std|sims)/' rhodium/statistics
fail_matches "backends must not import optional diagram tooling" \
  '^[[:space:]]+"[^"]*diagram/' rhodium/backend
fail_matches "backends must not import optional event tooling" \
  '^[[:space:]]+"[^"]*event/' rhodium/backend
fail_matches "diagram tooling must not import optional event tooling" \
  '^[[:space:]]+"[^"]*event/' rhodium/diagram
fail_matches "event tooling must not import backend, formal, or standard-library modules" \
  '(backend/|formal/|std/)' rhodium/event
fail_matches "standard library must not import Rhodium implementation packages" \
  '^[[:space:]]+.*(core/|compile/|lowering/|analysis/|backend/|event/|frontend/|formal/)' rhodium/std
fail_matches "Rhodium packages, including std, must not import the flow library" \
  '^[[:space:]]*(import[[:space:]]+)?(lib\()?"([^"]*/)?flow/' rhodium
fail_matches "flow must use collection imports for its public library dependencies" \
  '^[[:space:]]*(import[[:space:]]+)?"[^"]*\.(rhm|rhdl|rkt)"' flow
while IFS= read -r flow_file; do
  while IFS= read -r dependency; do
    case "$dependency" in
      flow/*.rhdl|rhodium/std/*.rhdl)
        if [[ "$dependency" != *'..'* && -f "$dependency" ]]; then
          continue
        fi
        ;;
    esac
    echo "flow may import only existing flow and std modules through the public language: $flow_file imports $dependency" >&2
    exit 1
  done < <(sed -n 's/.*lib("\([^\"]*\)").*/\1/p' "$flow_file")
done < <(find flow -type f \( -name '*.rhdl' -o -name '*.rhm' \) ! -path '*/tests/*' | sort)
fail_matches "the flow facade must aggregate existing bindings without defining behavior" \
  '^[[:space:]]*(def|fun|class|interface|operator|expr\.|defn\.|annot\.|dot\.|reducer\.|circuit|sync_circuit|bundle)' flow/main.rhdl
fail_matches "Rhodium packages must not import the external CHI domain library" \
  '^[[:space:]]+.*chi/' rhodium
fail_matches "Rhodium packages must not import the external HardFloat domain library" \
  '^[[:space:]]+.*hardfloat/' rhodium
fail_matches "Rhodium packages must not import simulation harnesses" \
  '^[[:space:]]+.*sims/' rhodium
fail_matches "CHI must not import simulation harnesses" \
  '^[[:space:]]+.*sims/' chi
fail_matches "processor cores must not import simulation harnesses" \
  '^[[:space:]]+.*sims/' cores
fail_matches "devices must not import simulation harnesses" \
  '^[[:space:]]+.*sims/' devices
fail_matches "SoCs must expose hardware boundaries instead of importing simulation harnesses" \
  '^[[:space:]]+.*sims/' socs
for package in rhodium chi cores devices socs sims; do
  fail_matches "$package must not import post-CIRCT SRAM or VLSI policy" \
    '^[[:space:]]+.*(sram/|vlsi/)' "$package"
done
fail_matches "standard language assembly must not import analysis, core, lowering, backend, or formal modules" \
  '^[[:space:]]+"[^"]*(analysis|core|compile|lowering|backend|formal)/' rhodium/language.rhm
fail_matches "base language assembly must not import analysis, core, lowering, backend, or formal modules" \
  '^[[:space:]]+"[^"]*(analysis|core|compile|lowering|backend|formal)/' rhodium/base/language.rhm
fail_matches "the standard frontend must aggregate only the foundation and frontend layers" \
  '^[[:space:]]+"[^"]*(analysis/|core/|compile/|lowering/|kernel\.rhm|support/)' rhodium/frontend/standard.rhm
fail_matches "the standard frontend must not implement feature behavior" \
  '^[[:space:]]*(def|fun|class|interface|operator|expr\.|defn\.|annot\.|dot\.|reducer\.)' rhodium/frontend/standard.rhm
fail_matches "the frontend foundation must not depend on layers or the standard aggregator" \
  '^[[:space:]]+"[^"]*(layers/|standard\.rhm)' rhodium/frontend/foundation.rhm
fail_matches "frontend support must not depend on profiles or language layers" \
  '^[[:space:]]+"[^"]*(foundation\.rhm|standard\.rhm|layers/)' rhodium/frontend/support
fail_matches "frontend layers must not depend on profiles or the standard aggregator" \
  '^[[:space:]]+"[^"]*(foundation\.rhm|standard\.rhm)' rhodium/frontend/layers
fail_matches "frontend layers must not import sibling layers" \
  '^[[:space:]]+"(bool|bundle|cast|comb|conditional|dpi|enum|expanding-arithmetic|hierarchy|interface|memory|one-hot|sequential|sync|sync-memory|vector|wire)\.rhm"' rhodium/frontend/layers

while IFS= read -r layer_file; do
  layer_name="$(basename "$layer_file")"
  if ! grep -Fq "| \`$layer_name\` |" rhodium/DEVELOPING.md; then
    echo "frontend layer is missing from the rhodium/DEVELOPING.md dependency table: $layer_file" >&2
    exit 1
  fi
done < <(find rhodium/frontend/layers -maxdepth 1 -type f -name '*.rhm' | sort)

while IFS= read -r library_file; do
  documented_path="${library_file#rhodium/}"
  dependency_row="$(grep -F "| \`$documented_path\` |" rhodium/DEVELOPING.md || true)"
  if [[ -z "$dependency_row" ]]; then
    echo "library module is missing from the rhodium/DEVELOPING.md dependency table: $library_file" >&2
    exit 1
  fi
  while IFS= read -r dependency; do
    [[ -z "$dependency" ]] && continue
    documented_dependency="${dependency#rhodium/}"
    if [[ "$dependency_row" != *"\`$documented_dependency\`"* ]]; then
      echo "library dependency is missing from the rhodium/DEVELOPING.md table: $documented_path imports $documented_dependency" >&2
      exit 1
    fi
  done < <(sed -n 's/.*lib("\([^\"]*\.rhdl\)").*/\1/p' "$library_file")
done < <(find rhodium/std flow -type f -name '*.rhdl' ! -path '*/tests/*' | sort)

fail_test_matches "core tests must not import lowering, analysis, or backend modules" \
  '^[[:space:]]+"[^"]*(compile|lowering|analysis|backend)/' rhodium/core/tests
fail_test_matches "analysis tests must not import frontend, backend, formal, or standard-library modules" \
  '^[[:space:]]+"[^"]*(frontend|backend|formal|std)/' rhodium/analysis/tests
fail_test_matches "lowering tests must remain independent of frontend and backend modules" \
  '^[[:space:]]+"[^"]*(compile|frontend|backend|analysis|formal|std)/' rhodium/lowering/tests
fail_test_matches "frontend tests must not import backend modules" \
  '^[[:space:]]+"[^"]*backend/' rhodium/frontend/tests

unexpected_top_level="$(find rhodium -maxdepth 1 -type f \
  ! -name 'README.md' ! -name 'DEVELOPING.md' ! -name 'CLOCKING_PLAN.md' \
  ! -name 'main.rkt' ! -name 'language.rhm' -print)"
if [[ -n "$unexpected_top_level" ]]; then
  echo "rhodium root may contain only architecture documents, the reader shim, and language assembly" >&2
  echo "$unexpected_top_level" >&2
  exit 1
fi

unexpected_racket="$(find rhodium -type f -name '*.rkt' \
  ! -path '*/tests/*' \
  ! -path 'rhodium/main.rkt' \
  ! -path 'rhodium/base/main.rkt' \
  ! -path 'rhodium/base/lang/reader.rkt' \
  ! -path 'rhodium/formal/engine.rkt' \
  ! -path 'rhodium/formal/refinement.rkt' \
  ! -path 'rhodium/formal/refinement-terms.rkt' \
  ! -path 'rhodium/formal/transaction-induction.rkt' \
  ! -path 'rhodium/formal/spec-native.rkt' \
  ! -path 'rhodium/formal/spec-engine.rkt' -print)"
if [[ -n "$unexpected_racket" ]]; then
  echo "only #lang reader shims and the named formal execution adapters may use the .rkt extension" >&2
  echo "$unexpected_racket" >&2
  exit 1
fi

unexpected_rtl_sources="$(find . -path './.git' -prune -o -type f -name '*.rhdl' \
  ! -path './examples/*' ! -path './rhodium/*/tests/*' ! -path './rspecl/tests/*' \
  ! -path './rhodium/std/*' ! -path './flow/*' ! -path './riscv/rtl/*' \
  ! -path './noc/rtl/*' \
  ! -path './devices/*' \
  ! -path './hardfloat/*' \
  ! -path './chi/*' \
  ! -path './sims/*' ! -path './socs/*' ! -path './cores/*' ! -path './vlsi/src/*' -print)"
if [[ -n "$unexpected_rtl_sources" ]]; then
  echo ".rhdl files may appear only in std, flow, domain libraries, public adapters, examples, concrete cores and systems, simulation harnesses, physical-design fixtures, and frontend fixtures" >&2
  echo "$unexpected_rtl_sources" >&2
  exit 1
fi
