#!/bin/sh
set -eu
cd "$(dirname "$0")"
exe=${1:-build-lite/Guide}
if [ "$#" -eq 0 ] && [ ! -x "$exe" ]; then exe=build/Guide; fi
if [ ! -x "$exe" ]; then echo "找不到可执行文件 $exe，请先运行 sh build-linux.sh。" >&2; exit 1; fi
out=${2:-runs/$(date -u +%Y%m%dT%H%M%SZ)}
mkdir -p "$out"
python3 tests/test_reactor.py --exe "$exe" --out "$out/reactor" --idle 256 --parallel 16 --rounds 32 --timeout-ms "${IDLE_TIMEOUT_MS:-8000}"
python3 tests/test_tour_linux.py --exe "$exe" --out "$out/tour-linux"
echo "结果保存在 $out"
