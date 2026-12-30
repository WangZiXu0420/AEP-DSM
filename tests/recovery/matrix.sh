#!/usr/bin/env bash
# One complete client + node trial per configuration unless RUNS is set.
set -euo pipefail
root=$(realpath -m "${1:?Pass a fresh output directory}")
mkdir -p "$root"
cd "$(dirname "$0")"
test_case() {
    local label=$1 mode=$2 opt=$3 cc=$4 ld=$5 dir
    shift 5
    dir="$root/$label"
    mkdir "$dir"
    make -sj4 MODE="$mode" OPT="$opt" CC="$cc" LDFLAGS="$ld" OUT="$dir/bin"
    python3 run.py --runs "${RUNS:-1}" --bin-dir "$dir/bin" --out "$dir/data" "$@"
    python3 diagnose.py "$dir/data" "$dir/summary"
}
test_case direct direct -O3 "${CC:-gcc}" ""
test_case native native -O2 "${CC:-gcc}" ""
test_case shared shared -O2 "${CC:-gcc}" ""
test_case lto direct "-O3 -flto -DNDEBUG" "${CC:-gcc}" "" --hot 64 --roots 100000 --objects 200000
test_case debug native -O0 "${CC:-gcc}" "" --hot 4096 --roots 250000 --objects 500000
if [[ -n ${AEP_CC:-} ]]; then
    test_case musl aep-sim -O3 "$AEP_CC" -static
    if readelf -rW "$root/musl/bin/aep" | grep -q IRELATIVE; then
        echo 'Unexpected runtime relocation in musl test' >&2
        exit 1
    fi
fi
