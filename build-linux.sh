#!/bin/sh
set -eu
cd "$(dirname "$0")"
mode=${1:-lite}

case "$mode" in
  full) lite=OFF; build=build ;;
  lite) lite=ON; build=build-lite ;;
  *) echo 'Usage: sh build-linux.sh [full|lite]' >&2; exit 2 ;;
esac
if [ "$lite" = OFF ] && [ ! -s models/qwen.gguf ]; then
    echo '请先运行 python3 tools/fetch_qwen.py，或使用 sh build-linux.sh lite。' >&2
    exit 1
fi
avx=OFF
if grep -qw avx2 /proc/cpuinfo && grep -qw fma /proc/cpuinfo && grep -qw f16c /proc/cpuinfo; then avx=ON; fi
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS_RELEASE="-O1 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O1 -DNDEBUG" \
  -DZHUXUN_AVX2="${AVX2:-$avx}" -DZHUXUN_EVIDENCE_ONLY="$lite"
cmake --build "$build" --parallel "${JOBS:-3}"
ctest --test-dir "$build" --output-on-failure
printf '启动导览服务  ./%s/Guide\n' "$build"
