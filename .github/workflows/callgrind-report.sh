#!/bin/bash
#
# Reports of the callgrind CI job (devshell.yml), from the results that
# dbld/callgrind-filterx and dbld/callgrind-routing left under
# $CALLGRIND_BUILD_DIR (dbld/build by default) for the "base" and "pr"
# profiles.
#
#   callgrind-report.sh summary
#       Prints the routing table as markdown, for the job summary.
#
#   callgrind-report.sh comment BASE_HEAD PR_HEAD OUTPUT
#       Writes the PR comment to OUTPUT as {"body": ...}, or leaves OUTPUT
#       empty if there is nothing to report.

set -e

BUILD_DIR="${CALLGRIND_BUILD_DIR:-dbld/build}"

# Insert thousands separators, preserving a leading +/- sign.
group() {
	printf '%s' "$1" | sed -E ':a;s/^([+-]?[0-9]+)([0-9]{3})/\1,\2/;ta'
}

pct() {
	awk -v b="$1" -v p="$2" 'BEGIN { if (b > 0) printf "%+.2f", (p - b) / b * 100; else printf "n/a" }'
}

# routing_value PROFILE KEY
routing_value() {
	sed -n "s/^$2=//p" "${BUILD_DIR}/callgrind-routing/$1/results.txt" 2>/dev/null
}

extract_ir() {
	grep -m1 'PROGRAM TOTALS' "$1" | grep -oE '[0-9,]+' | head -1 | tr -d ','
}

summary() {
	echo "#### Routing per-message cost (callgrind)"
	echo
	echo "4 connections, $(routing_value pr messages) messages in total, tcp() to file(\"/dev/null\"). Cycles are estimated from the cache simulation."
	echo
	echo "| | Ir/msg (base) | Ir/msg (PR) | cycles/msg (base) | cycles/msg (PR) |"
	echo "| --- | --- | --- | --- | --- |"
	for side in input output total; do
		echo "| ${side} | $(routing_value base ${side}_ir_per_msg) | $(routing_value pr ${side}_ir_per_msg) | $(routing_value base ${side}_cycles_per_msg) | $(routing_value pr ${side}_cycles_per_msg) |"
	done
}

# filterx section: only for PRs that change filterx code, sets FILTERX_SECTION
FILTERX_SECTION=""
filterx_section() {
	local base_head="$1" pr_head="$2"
	local pr_annotate="${BUILD_DIR}/callgrind-filterx/pr/callgrind_annotate.txt"
	local base_annotate="${BUILD_DIR}/callgrind-filterx/base/callgrind_annotate.txt"
	local base_ir pr_ir diff verdict

	if ! git diff --name-only "${base_head}" "${pr_head}" | grep -v test | grep -qE '(^|/)filterx'; then
		echo "::notice::PR does not change filterx code (excluding tests), no filterx section"
		return
	fi
	if [[ ! -f "${pr_annotate}" || ! -f "${base_annotate}" ]]; then
		echo "::notice::Missing filterx callgrind profile (base build may have failed), no filterx section"
		return
	fi

	base_ir=$(extract_ir "${base_annotate}")
	pr_ir=$(extract_ir "${pr_annotate}")
	if [[ -z "${base_ir}" || -z "${pr_ir}" ]]; then
		echo "::notice::Could not parse filterx instruction counts, no filterx section"
		return
	fi

	diff=$((pr_ir - base_ir))
	if [[ "${diff}" -gt 0 ]]; then
		verdict='**increase**'
	elif [[ "${diff}" -lt 0 ]]; then
		verdict='**decrease**'
	else
		verdict='**no change**'
	fi

	FILTERX_SECTION=$(
		echo "This Pull Request changes filterx code. The filterx callgrind benchmark reports ${verdict} in instruction count."
		echo
		echo "| | Instructions (Ir) | Diff (Ir) | Diff (%) |"
		echo "| --- | --- | --- | --- |"
		echo "| base | $(group "${base_ir}") | 0 | 0.00% |"
		echo "| PR | $(group "${pr_ir}") | $(group "$(printf '%+d' "${diff}")") | $(pct "${base_ir}" "${pr_ir}")% |"
	)
	echo "::notice::filterx callgrind diff: ${diff} Ir"
}

comment() {
	local base_head="$1" pr_head="$2" output="$3"
	local body

	: > "${output}"

	filterx_section "${base_head}" "${pr_head}"

	if [[ -z "${FILTERX_SECTION}" ]]; then
		echo "::notice::No callgrind results to report"
		return
	fi

	body=$(
		echo "#### Callgrind instruction count changes"
		[[ -z "${FILTERX_SECTION}" ]] || printf '\n%s\n' "${FILTERX_SECTION}"
	)

	jq -n --arg body "${body}" '{body: $body}' > "${output}"
	echo "::notice::Generated callgrind comment"
}

case "$1" in
	summary)
		summary
		;;
	comment)
		[[ $# -eq 4 ]] || { echo "Usage: $0 comment BASE_HEAD PR_HEAD OUTPUT" >&2; exit 1; }
		comment "$2" "$3" "$4"
		;;
	*)
		echo "Usage: $0 summary | comment BASE_HEAD PR_HEAD OUTPUT" >&2
		exit 1
		;;
esac
