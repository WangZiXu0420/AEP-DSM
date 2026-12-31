#!/usr/bin/env bash
set -euo pipefail
out=$(realpath -m "${1:-.}")
cd "$(dirname "$0")"
mkdir -p "$out/.build"
tmp=$(mktemp -d "$out/.build/peers.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
python3 peers.py "$out/.build" "$tmp"
read -ra opt <<<"${OPT:--O3}"
flags=("${opt[@]}" -UNDEBUG -g -pthread -fno-omit-frame-pointer -march=native)
C=$tmp/cxl
L=$tmp/lightning
"${CXX:-g++}" "${flags[@]}" -fPIC -std=c++20 -I"$C/include" cxl.cpp \
    "$C"/src/{recovery,cxl_shm,alloc,cxl_ref,page,segment,page_queue,transfer,hash_index}.cpp \
    -latomic -lnuma -o "$tmp/cxl-test"
check=$(objdump -d "$tmp/cxl-test" | grep -Ew 'sfence|clwb')
grep -qw sfence <<<"$check"
grep -qw clwb <<<"$check"
"${CXX:-g++}" "${flags[@]}" -include "$PWD/lt_memory.h" -iquote "$PWD" -std=gnu++17 -fPIE -pie \
    -I"$L/inc" lightning.cpp "$L"/src/*.cc -lrt -o "$tmp/lightning-test"
mv "$tmp/cxl-test" "$out/cxl"
mv "$tmp/lightning-test" "$out/lightning"
