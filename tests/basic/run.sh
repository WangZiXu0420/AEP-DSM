#!/bin/sh
set -eu

cd "$(dirname "$0")"
musl_cc=${MUSL_CC:-../../musl-for-aep/obj/musl-gcc}
make -C ../../loader DEBUG="${DEBUG:-0}" pv_loader
"$musl_cc" -g -nostartfiles -static -o fdlhelper fdlhelper.c \
    -Wl,-T,../custom.ld -e my_entry_point -mcmodel=medium -Wl,--no-relax
"${CC:-gcc}" -o run run.c
exec ./run
