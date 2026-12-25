#!/bin/bash
# Boot time, app start, install, idle CPU and memory: the same steps as droidcrate's bench/bench.sh. About a minute.
#   scripts/bench.sh DIR [PORT]   boots and stops the instance in DIR a few times
set -uo pipefail
cd "$(dirname "$0")/.." || exit 1
P=com.example.testingdroidsim
APK=${APK:-$HOME/AndroidStudioProjects/TestingDroidSim/app/build/outputs/apk/debug/app-debug.apk}
where=${1:-}
[[ -n $where ]] || { sed -n '3p' "$0" >&2; exit 2; }

within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
now() { perl -MTime::HiRes=time -e 'printf "%.3f\n", time'; }
since() { perl -MTime::HiRes=time -e 'printf "%.2f\n", time - shift' "$1"; }
median() { sort -n | awk '{a[NR] = $1} END {print a[int((NR + 1) / 2)]}'; }
sh_() { within 30 adb -s "$D" shell "$@" < /dev/null | tr -d '\r'; }

port=${2:-5650}; D=127.0.0.1:$port
pids() { ps -axo pid=,args= | awk -v r="$(cd "$where" && pwd -P)/run" 'index($0, r) && !/awk/ && !/ window / {print $1}'; }
start() {
  ./build/droidcrate-engine boot --instance "$where" --port "$port" > build/bench.log 2>&1 &
  disown
  while [[ $(within 3 adb connect "$D" 2> /dev/null) != *"connected to"* ]]; do sleep 0.1; done
  until [[ $(sh_ getprop sys.boot_completed 2> /dev/null) == 1 ]]; do sleep 0.1; adb connect "$D" > /dev/null; done
}
stop() { adb disconnect "$D" > /dev/null 2>&1; ./build/droidcrate-engine stop "$where" > /dev/null; }
stop; for _ in 1 2 3; do t=$(now); start; since "$t"; stop; sleep 1; done > build/bench.boot
echo "boot to sys.boot_completed over adb: $(median < build/bench.boot) s  ($(paste -sd' ' build/bench.boot))"
start; sleep 8
for _ in 1 2 3; do sh_ pm uninstall $P > /dev/null; t=$(now); within 60 adb -s "$D" install -r -g "$APK" > /dev/null || echo "install failed" >&2; since "$t"; done > build/bench.install
echo "install: $(median < build/bench.install) s"

A=$(sh_ cmd package resolve-activity --brief $P | tail -1)
for _ in 1 2 3 4 5 6 7 8; do
  sh_ am force-stop $P; sleep 1
  t=$(now); ms=$(sh_ am start -W -n "$A" | awk '/TotalTime/ {print $2}'); echo "$ms $(since "$t")"
done > build/bench.app
echo "cold app start: $(cut -d' ' -f1 build/bench.app | median) ms TotalTime, $(cut -d' ' -f2 build/bench.app | median) s with adb"

sleep 10
cpu() { ps -o time= -p "$(pids | paste -sd, -)" | awk '{n = split($1, a, ":"); s = 0; for (i = 1; i <= n; i++) s = s * 60 + a[i]; t += s} END {print t}'; }
c=$(cpu); sleep 15; echo "idle with the app open: $(perl -e 'printf "%.1f", ($ARGV[1] - $ARGV[0]) / 15 * 100' "$c" "$(cpu)") % of one core"
# shellcheck disable=SC2046
footprint $(pids) > build/bench.footprint 2>&1
# footprint counts a page again for every process that got it from the zygote and still shares it. What Android really
# costs is what the Mac gets back when it stops. Other programs move this by some tens of MB.
echo "memory, as Apple's footprint counts it: $(awk '/^Summary Footprint/ {print $3, $4}' build/bench.footprint) in $(pids | grep -c .) processes"
used() {
  for _ in 1 2 3; do vm_stat; sleep 1; done | awk '/Anonymous pages/ {n += $3} /stored in compressor/ {n += $5} /wired down/ {n += $4} END {printf "%d", n / 3 * 16384 / 1048576}'
}
u=$(used); stop; sleep 3; echo "memory, what the Mac gets back when it stops: $((u - $(used))) MB"
