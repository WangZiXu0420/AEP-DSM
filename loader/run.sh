#!/bin/sh
set -eu

cd "$(dirname "$0")"
make clean
export DEBUG=1
exec ../tests/basic/run.sh
