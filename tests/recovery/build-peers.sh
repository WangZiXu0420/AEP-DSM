#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
C=${CXL_TREE:?Directory with the instrumented CXL-SHM source}
L=${LIGHTNING_TREE:?Directory with the counted Lightning source}
read -ra opt <<<"${OPT:--O3}"
flags=("${opt[@]}" -UNDEBUG -g -pthread -fno-omit-frame-pointer -march=native)
"${CXX:-g++}" "${flags[@]}" -fPIC -std=c++20 -I"$C/off-incl" cxl.cpp "$C"/{rec,ref}.cpp \
    "$C"/cxl/src/{alloc,cxl_ref,page,segment,page_queue,transfer,hash_index}.cpp -latomic -lnuma -o cxl
check=$(objdump -d cxl | grep -Ew 'sfence|clwb|clflushopt|clflush')
if grep -Eqw 'clwb|clflushopt|clflush' <<<"$check"; then exit 1; fi
grep -cw sfence <<<"$check"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cp -r "$L/adapted" "$tmp/"
python3 lightning-mapping.py "$tmp/adapted"
L=$tmp
"${CXX:-g++}" "${flags[@]}" -include "$PWD/lt_memory.h" -iquote "$PWD" -std=gnu++17 -fPIE -pie -DMULTI -I"$L/adapted/inc" \
    lightning.cpp "$L"/adapted/src/*.cc -lrt -o lightning
