#!/usr/bin/env bash
# Compile and run the CPU temperature POC.  Run this inside WSL Ubuntu:
#   bash /mnt/d/project/new_start-101-nvtop添加CPU温度显示/nvtop/poc/run_poc.sh
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="${TMPDIR:-/tmp}/cpu_temp_poc"

echo "== 1. sysfs 温度接口原始内容 =="
shopt -s nullglob
found=0
for z in /sys/class/thermal/thermal_zone*; do
  found=1
  type="$(cat "$z/type" 2>/dev/null || echo unknown)"
  temp="$(cat "$z/temp" 2>/dev/null || echo unreadable)"
  printf '%-40s type=%-16s temp=%s\n' "$z" "$type" "$temp"
done
for h in /sys/class/hwmon/hwmon*; do
  for f in "$h"/temp*_input; do
    found=1
    name="$(cat "$h/name" 2>/dev/null || echo unknown)"
    lbl_file="${f%_input}_label"
    lbl="$(cat "$lbl_file" 2>/dev/null || echo -)"
    printf '%-48s name=%-14s label=%-20s temp=%s\n' \
      "$f" "$name" "$lbl" "$(cat "$f" 2>/dev/null || echo unreadable)"
  done
done
if [ "$found" -eq 0 ]; then
  echo "(没有找到任何 thermal_zone* 或 hwmon*/temp*_input 节点)"
fi

echo
echo "== 2. 编译 POC =="
gcc -O2 -Wall -Wextra -std=c11 -o "$BIN" "$SCRIPT_DIR/cpu_temp_poc.c"
echo "built: $BIN"

echo
echo "== 3. 运行 POC：每秒 1 次，共 10 次 =="
exec "$BIN" 1000 10
