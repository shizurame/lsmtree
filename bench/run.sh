#!/usr/bin/env bash
# Runs the benchmark REPEATS times and prints the median of each metric per workload.
# Usage: bench/run.sh <build-dir> <repeats> <out-file> [lsm_benchmark args...]
# Raw output of every run is written to <out-file>; medians are appended at the end.
set -euo pipefail
BUILD=$1; REPEATS=$2; OUT=$3; shift 3

{
  echo "# $(date -u +%Y-%m-%dT%H:%MZ)  args: $*"
  echo "# machine: $(sysctl -n machdep.cpu.brand_string 2>/dev/null || uname -m), $(( $(sysctl -n hw.memsize 2>/dev/null || echo 0) / 1073741824 )) GB RAM, $(sw_vers -productName 2>/dev/null) $(sw_vers -productVersion 2>/dev/null || uname -sr)"
  echo "# compiler: $(grep -m1 CMAKE_CXX_COMPILER: "$BUILD/CMakeCache.txt" | cut -d= -f2) ($("$(grep -m1 CMAKE_CXX_COMPILER: "$BUILD/CMakeCache.txt" | cut -d= -f2)" --version | head -1)), build type $(grep -m1 CMAKE_BUILD_TYPE: "$BUILD/CMakeCache.txt" | cut -d= -f2)"
  echo "# git: $(git rev-parse --short HEAD)$(git diff --quiet || echo '-dirty')"
} > "$OUT"

for i in $(seq 1 "$REPEATS"); do
  echo "## run $i" >> "$OUT"
  "$BUILD/lsm_benchmark" "$@" >> "$OUT"
done

# Median per workload of: ops/s, p50 us, p99 us, max us; plus summed bloom counters.
{
  echo
  echo "## medians over $REPEATS runs (workload, ops/s, p50_us, p99_us, max_us) and bloom totals (probes, skips, false positives)"
  grep '^RESULT,[A-Z],' "$OUT" | awk -F, '
    function median(arr, n,   i, j, t) {
      for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) if (arr[j] < arr[i]) { t = arr[i]; arr[i] = arr[j]; arr[j] = t }
      return (n % 2) ? arr[(n + 1) / 2] : (arr[n / 2] + arr[n / 2 + 1]) / 2
    }
    { w = $2; n[w]++; tp[w, n[w]] = $4; p50[w, n[w]] = $5; p99[w, n[w]] = $6; mx[w, n[w]] = $7
      probes[w] += $8; skips[w] += $9; fp[w] += $10; if ($11 != "ok") bad[w]++ }
    END {
      for (w in n) {
        for (i = 1; i <= n[w]; i++) { a[i] = tp[w, i]; b[i] = p50[w, i]; c[i] = p99[w, i]; d[i] = mx[w, i] }
        printf "MEDIAN,%s,%.0f,%.1f,%.1f,%.1f,probes=%d,skips=%d,fp=%d,check=%s\n", w, median(a, n[w]), median(b, n[w]), median(c, n[w]), median(d, n[w]), probes[w], skips[w], fp[w], (bad[w] ? "WRONG" : "ok")
      }
    }' | sort
} >> "$OUT"
tail -n 7 "$OUT"
