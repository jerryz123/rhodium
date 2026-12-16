#!/usr/bin/env bash
# Run one Moon-owned verification inventory and preserve the full report even on proof failure.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
name="${1:?report name}"
suite="${2:?suite file}"
args=(check --suite "$suite" --json)
if [[ -n "${3:-}" ]]; then args+=(--case "$3"); fi
mkdir -p .rhodium-cache/formal
report=".rhodium-cache/formal/$name.json"
status=0
tools/rspecl-prove "${args[@]}" > "$report" || status=$?
jq -se 'length == 1 and (.[0] | type == "array" and length > 0)' "$report" >/dev/null
jq -r '.[] | "\(.case) \(.arguments|join(" "))" as $config |
  (select(.missing != []) | "\($config): missing required goals: \(.missing)"),
  (.results[] | select(.accepted == false or .status == "deferred") |
    "\($config): \(.definition) \(.target) \(.status): \(.message // .conditions // [])")' "$report"
summary() {
  jq -r --arg name "$name" '
    "### Formal: " + $name,
    "Configurations: \(length); definitions across configurations: \(map(.definitions)|add); occurrences with specs: \(map(.covered_occurrences)|add)/\(map(.occurrences)|add).",
    ([.[].results[]] | group_by(.status) | map("\(.[0].status): \(length)") | join(", ")),
    "Contract occurrences: " + ([.[].contract_occurrences | to_entries[]] | group_by(.key) | map("\(.[0].key): \(map(.value)|add)") | join(", ")),
    "Slowest proof requests (including uncached dependencies):",
    ([.[].results[] | select(.goal)] | sort_by(-.milliseconds) | .[:5][] |
      "- \(.definition) / \(.target): \(.milliseconds) ms")
  ' "$report"
}
summary
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then summary >> "$GITHUB_STEP_SUMMARY"; fi
jq -e 'all(.[]; .passed)' "$report" >/dev/null || status=1
exit "$status"
