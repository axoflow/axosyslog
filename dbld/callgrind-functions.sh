# Shared by the dbld/callgrind-* tests, source it from a bash script running
# with `set -e`.  The functions use these variables:
#
#   outdir         results of the run, set by callgrind_setup_outdir
#   syslog_ng_pid  the valgrind process, set by callgrind_start

# Cache layout is coming from: Intel(R) Xeon(R) Platinum 8275CL CPU @ 3.00GHz
#
# LEVEL1_ICACHE_SIZE                 32768
# LEVEL1_ICACHE_ASSOC
# LEVEL1_ICACHE_LINESIZE             64
# LEVEL1_DCACHE_SIZE                 32768
# LEVEL1_DCACHE_ASSOC                8
# LEVEL1_DCACHE_LINESIZE             64
# LEVEL2_CACHE_SIZE                  1048576
# LEVEL2_CACHE_ASSOC                 16
# LEVEL2_CACHE_LINESIZE              64
# LEVEL3_CACHE_SIZE                  37486592
# LEVEL3_CACHE_ASSOC                 11
# LEVEL3_CACHE_LINESIZE              64
# LEVEL4_CACHE_SIZE
# LEVEL4_CACHE_ASSOC
# LEVEL4_CACHE_LINESIZE
#
# we are using L3 as the LL to model miss-to-memory style issues.
# with L2 as LL, we could simulate core-local behaviour.
#
# Unfortunately the L3 cache size is not a power of two (probably because
# the number of cores is not either), so I've rounded it to 32MB.
#
# we could be using L2 as the LL: --LL=1048576,16,64
CALLGRIND_CACHE_OPTS=(--I1=32768,8,64 --D1=32768,8,64 --LL=33554432,8,64 --cache-sim=yes)

# callgrind_setup_outdir NAME PROFILE
#
# Results go to /build/NAME/PROFILE, or to a new report directory under
# /build/NAME if PROFILE is empty.
callgrind_setup_outdir()
{
	local name="$1" prof="$2"

	mkdir -p "/build/$name"
	if [ "$prof" = "" ]; then
		outdir=$(mktemp -d -p "/build/$name" report-$(date +%H%M%S).XXXX)
	else
		outdir="/build/$name/$prof"
		rm -rf "$outdir"
		mkdir -p "$outdir"
	fi

	(cd /source && git log -1) > "$outdir/git-commit"

	export LD_PRELOAD=/usr/lib/$(uname -m)-linux-gnu/libjemalloc.so
	export MALLOC_CONF="tcache_gc_incr_bytes:1073741824"
}

# callgrind_start CONFIG [VALGRIND_OPTION...]
#
# Starts syslog-ng under callgrind in the background, with its control
# socket, persist file and log in $outdir.  Instrumentation is off at
# start, syslog-ng switches it on, see lib/compat/valgrind.h.
callgrind_start()
{
	local config="$1"
	shift

	cd "$outdir"
	valgrind --tool=callgrind --dump-instr=yes --compress-pos=no "${CALLGRIND_CACHE_OPTS[@]}" \
		--instr-atstart=no "$@" \
		--callgrind-out-file="$outdir/callgrind.out" \
		/install/sbin/syslog-ng -Fe -f "$config" \
			--control="$outdir/syslog-ng.ctl" \
			--persist-file="$outdir/syslog-ng.persist" \
			--pidfile="$outdir/syslog-ng.pid" \
			2>"$outdir/syslog-ng.log" &
	syslog_ng_pid=$!
}

callgrind_ctl()
{
	/install/sbin/syslog-ng-ctl "$@" --control="$outdir/syslog-ng.ctl"
}

# callgrind_abort MESSAGE: stops syslog-ng and fails the test
callgrind_abort()
{
	echo "$1"
	kill -TERM "$syslog_ng_pid" 2>/dev/null || true
	wait "$syslog_ng_pid" || true
	cat "$outdir/syslog-ng.log"
	exit 1
}

# callgrind_wait_until SECONDS COMMAND...
#
# Polls COMMAND until it succeeds, for SECONDS at most, or until syslog-ng
# exits.
callgrind_wait_until()
{
	local i tries=$(($1 * 10))

	shift
	for i in $(seq "$tries"); do
		"$@" && return 0
		kill -0 "$syslog_ng_pid" 2>/dev/null || return 1
		sleep 0.1
	done
	return 1
}

_callgrind_started_up()
{
	grep -q "syslog-ng starting up" "$outdir/syslog-ng.log"
}

# startup is slow under valgrind: the monolithic binary is large
callgrind_wait_for_startup()
{
	callgrind_wait_until 30 _callgrind_started_up || callgrind_abort "syslog-ng did not start up"
}

callgrind_stop()
{
	kill -TERM "$syslog_ng_pid"
	wait "$syslog_ng_pid"
}

callgrind_annotate_tree()
{
	callgrind_annotate --auto=no --tree=both --threshold=80 "$outdir/callgrind.out" > "$outdir/callgrind_annotate.txt"
}

# callgrind_print_hint DBLD_ROOT: where to find the profile on the host
callgrind_print_hint()
{
	echo -en "\nTo see profile details do:\nless "
	echo "$outdir/callgrind_annotate.txt" | sed -e "s,^/,$1/,"
}
