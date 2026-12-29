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
#       Writes the PR comment to OUTPUT as {"body": ..., "triggered": ...}.
#       comment-callgrind-changes.yml creates the comment only when it is
#       triggered, but keeps updating it once it exists.

set -e

BUILD_DIR="${CALLGRIND_BUILD_DIR:-dbld/build}"

# Only Ir changes of at least this much trigger a comment on their own, the
# estimated cycles are too noisy.  Between runs of the same binary Ir/msg
# moves less than 0.1% on the input side, but up to ~0.9% on the output side,
# which is much cheaper and depends on how many times the writer wakes up.
declare -A ROUTING_THRESHOLD_PCT=([input]=0.2 [output]=1.0 [total]=0.3)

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

# routing section: for every PR, so that an existing comment keeps current
# numbers.  Sets ROUTING_SECTION, and ROUTING_CHANGED if a side moved beyond
# the noise.
ROUTING_SECTION=""
ROUTING_CHANGED=""
routing_section() {
	local side metric b p side_verdict verdict rows="" improved="" worse=""
	local -A v

	if [[ -z "$(routing_value pr messages)" || -z "$(routing_value base messages)" ]]; then
		echo "::notice::Missing routing callgrind results (base may predate the test), no routing section"
		return
	fi

	for side in input output total; do
		for metric in ir cycles; do
			b=$(routing_value base "${side}_${metric}_per_msg")
			p=$(routing_value pr "${side}_${metric}_per_msg")
			v[${metric}_base]=$b v[${metric}_pr]=$p v[${metric}_pct]=$(pct "$b" "$p")
		done
		# only Ir decides, the cycle estimate is too noisy
		side_verdict=$(awk -v d="${v[ir_pct]}" -v t="${ROUTING_THRESHOLD_PCT[${side}]}" \
			'BEGIN { if (d == "n/a") print "n/a"; else if (d <= -t) print "improved"; else if (d >= t) print "worse"; else print "within noise" }')
		case "${side_verdict}" in
			improved) improved="${improved} ${side}" ;;
			worse) worse="${worse} ${side}" ;;
		esac
		rows="${rows}| ${side} | $(group "${v[ir_base]}") | $(group "${v[ir_pr]}") | ${v[ir_pct]}% | $(group "${v[cycles_base]}") | $(group "${v[cycles_pr]}") | ${v[cycles_pct]}% | ${side_verdict} |"$'\n'
	done

	if [[ -n "${improved}" && -n "${worse}" ]]; then
		verdict='**mixed results**'
	elif [[ -n "${improved}" ]]; then
		verdict='**improvement**'
	elif [[ -n "${worse}" ]]; then
		verdict='**deterioration**'
	else
		verdict='**no significant change**'
	fi

	ROUTING_SECTION=$(
		echo "The routing callgrind benchmark (4 tcp() connections to file(\"/dev/null\"), $(routing_value pr messages) messages) reports ${verdict} in per-message cost. A change counts when Ir/msg moves at least ${ROUTING_THRESHOLD_PCT[input]}% on the input side, ${ROUTING_THRESHOLD_PCT[output]}% on the output side or ${ROUTING_THRESHOLD_PCT[total]}% in total. The cycles are estimated from the cache simulation and are too noisy to decide."
		echo
		echo "| | Ir/msg (base) | Ir/msg (PR) | Diff (%) | cycles/msg (base) | cycles/msg (PR) | Diff (%) | |"
		echo "| --- | --- | --- | --- | --- | --- | --- | --- |"
		printf '%s' "${rows}"
	)
	ROUTING_CHANGED="${improved}${worse}"
	echo "::notice::routing callgrind: improved:${improved:- none}, worse:${worse:- none}"
}

comment() {
	local base_head="$1" pr_head="$2" output="$3"
	local triggered body

	: > "${output}"

	filterx_section "${base_head}" "${pr_head}"
	routing_section

	if [[ -n "${FILTERX_SECTION}" || -n "${ROUTING_CHANGED}" ]]; then
		triggered=true
	else
		triggered=false
	fi

	body=$(
		echo "#### Callgrind instruction count changes"
		[[ -z "${FILTERX_SECTION}" ]] || printf '\n%s\n' "${FILTERX_SECTION}"
		[[ -z "${ROUTING_SECTION}" ]] || printf '\n%s\n' "${ROUTING_SECTION}"
		[[ -n "${FILTERX_SECTION}${ROUTING_SECTION}" ]] || printf '\nNo callgrind results for this revision, see the log of the callgrind job.\n'
	)

	jq -n --arg body "${body}" --argjson triggered "${triggered}" '{body: $body, triggered: $triggered}' > "${output}"
	echo "::notice::Generated callgrind comment (triggered: ${triggered})"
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
