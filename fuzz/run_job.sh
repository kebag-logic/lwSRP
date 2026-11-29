#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Run one restartable fuzz job: one libFuzzer process on one harness.
#
# Usage: FUZZ_WORK=DIR fuzz/run_job.sh HARNESS SEED [SECONDS [BUILD]]
#   HARNESS  mrpdu, msrp, mvrp or mmrp
#   SEED     the libFuzzer random seed, a positive integer
#   SECONDS  run time, default 1200 (20 minutes)
#   BUILD    default (both options off) or milan-scale (LWSRP_MILAN and
#            LWSRP_SCALE on), default default
# FUZZ_WORK is a scratch directory outside the checkout. The first job of a
# build builds the harnesses into FUZZ_WORK/build-BUILD and writes the seeds
# into FUZZ_WORK/seeds; later jobs only rebuild what changed. Jobs on one
# harness and build share the corpus FUZZ_WORK/corpus/BUILD-HARNESS, so a job
# that stops early loses only its time, and any number may run at once. A
# finding is written to FUZZ_WORK/artifacts/BUILD-HARNESS/ and the job exits
# non-zero; the log is FUZZ_WORK/logs/BUILD-HARNESS-SEED.log.
# See doc/fuzzing.md.
set -euo pipefail

usage() {
    echo "usage: FUZZ_WORK=DIR $0 mrpdu|msrp|mvrp|mmrp SEED [SECONDS [default|milan-scale]]" >&2
    exit 2
}

[[ $# -ge 2 && $# -le 4 ]] || usage
harness=$1
seed=$2
seconds=${3:-1200}
variant=${4:-default}
case $harness in mrpdu | msrp | mvrp | mmrp) ;; *) usage ;; esac
case $variant in
    default) options=(-DLWSRP_MILAN=OFF -DLWSRP_SCALE=OFF) ;;
    milan-scale) options=(-DLWSRP_MILAN=ON -DLWSRP_SCALE=ON) ;;
    *) usage ;;
esac
[[ $seed =~ ^[1-9][0-9]*$ && $seconds =~ ^[1-9][0-9]*$ ]] || usage
[[ -n ${FUZZ_WORK:-} ]] || { echo "$0: set FUZZ_WORK to a scratch directory" >&2; exit 2; }

source_dir=$(cd "$(dirname "$0")" && pwd)
build=$FUZZ_WORK/build-$variant
name=$variant-$harness
corpus=$FUZZ_WORK/corpus/$name
artifacts=$FUZZ_WORK/artifacts/$name
log=$FUZZ_WORK/logs/$name-$seed.log
mkdir -p "$FUZZ_WORK/logs" "$corpus" "$artifacts"

# One job at a time builds; the others wait, then find the build current.
(
    flock 9
    if [[ ! -f $build/CMakeCache.txt ]]; then
        cmake -S "$source_dir" -B "$build" -DCMAKE_C_COMPILER=clang "${options[@]}" >/dev/null
    fi
    cmake --build "$build" >/dev/null
    if [[ ! -d $FUZZ_WORK/seeds ]]; then
        "$build/make_seeds" "$FUZZ_WORK/seeds"
    fi
    if [[ -z $(ls -A "$corpus") ]]; then
        cp "$FUZZ_WORK/seeds/$harness"/* "$corpus/"
    fi
) 9>"$FUZZ_WORK/build.lock"

# A smaller allocator quarantine keeps many concurrent jobs within memory.
# Inputs run in milliseconds; the 25 s timeout allows for a loaded host.
export ASAN_OPTIONS=${ASAN_OPTIONS:-quarantine_size_mb=64:detect_leaks=1}
"$build/fuzz_$harness" -seed="$seed" -max_total_time="$seconds" -timeout=25 -rss_limit_mb=2048 \
    -dict="$source_dir/mrpdu.dict" -artifact_prefix="$artifacts/" "$corpus" >"$log" 2>&1
