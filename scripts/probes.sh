#!/bin/bash
# Development only: the 15 checks droidcrate's benchmark uses for what a phone can do, on a booted instance.
#   scripts/probes.sh DIR [PORT] [PART...]     PART: basic apps location links network permissions tablet (default: all)
# They are instrumentation tests in the TestingDroidSim project (droidcrate's bench/probes has copies).
set -uo pipefail
cd "$(dirname "$0")/.."
dir="${1:?usage: scripts/probes.sh DIR [PORT] [PART...]}"; port="${2:-5650}"; shift; [[ $# -gt 0 ]] && shift
parts=" ${*:-basic apps location links network permissions tablet} "
serial="127.0.0.1:$port" pkg=com.example.testingdroidsim
runner="$pkg.test/androidx.test.runner.AndroidJUnitRunner" tests="$pkg.LimitsProbeTest" passed=0 count=0
apks="${PROBE_APKS:-$HOME/AndroidStudioProjects/TestingDroidSim/app/build/outputs/apk}"
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
sh_() { within 20 adb -s "$serial" shell "$@"; }
part() { [[ "$parts" == *" $1 "* ]]; }
quiet() { sh_ am instrument -w -e class "$tests#$1" "$runner" >/dev/null 2>&1; }
probe() {   # probe NAME CLASS#METHOD
  local out from=$SECONDS
  out="$(within 45 adb -s "$serial" shell am instrument -w -e class "$2" "$runner" 2>&1 | tr -d '\r')"
  count=$((count + 1))
  if grep -q "^OK (1 test)" <<<"$out"; then passed=$((passed + 1)); echo "PASS  $1  ($((SECONDS - from)) s)"
  else echo "FAIL  $1  ($((SECONDS - from)) s)  $(awk '/^Error in /{ getline; print; exit } /shortMsg=|INSTRUMENTATION_FAILED|Process crashed/{ print; exit }' <<<"$out" | cut -c1-200)"; fi
}
within 10 adb connect "$serial" >/dev/null
# Right after the start, Android isn't ready for apps yet, see wait_booted in droidcrate
sh_ 'i=0; until [ -d /sdcard/Android ] && [ -n "$(dumpsys backup)" ] || [ $i -ge 50 ]; do sleep 0.1; i=$((i + 1)); done'
within 40 adb -s "$serial" install -r -g "$apks/debug/app-debug.apk" | grep -v "^Performing\|^Success"
within 40 adb -s "$serial" install -r -g "$apks/androidTest/debug/app-debug-androidTest.apk" | grep -v "^Performing\|^Success"
location="android.permission.ACCESS_FINE_LOCATION android.permission.ACCESS_COARSE_LOCATION"
for p in $location; do sh_ pm grant $pkg "$p"; done

if part basic; then
  probe sanity "$tests#sanity"
  probe gms "$tests#gmsUsable"
  probe camera "$tests#cameraPresent"
  probe multiprocess "$tests#remoteProcessService"
fi
if part apps; then
  probe compose_click "$pkg.ComposeProbeTest#composeClick"
  probe webview_in_test "$tests#webViewInInstrumentation"
  probe uiautomator_cross_pkg "$tests#uiAutomatorSeesLauncher"
  probe lifecycle_stop "$tests#activityStopsInBackground"
fi
if part location; then
  sh_ appops set com.android.shell android:mock_location allow
  old="$(sh_ ls /system/bin/droidcrate-location 2>/dev/null | grep "^/")"   # before Android 12, see tools/
  [[ -n "$old" ]] || { sh_ cmd location set-location-enabled true; sh_ cmd location providers add-test-provider gps >/dev/null 2>&1; }
  { sleep 5; [[ -z "$old" ]] || { sh_ droidcrate-location 52.2297 21.0122; exit; }; sh_ cmd location providers set-test-provider-enabled gps true; sh_ cmd location providers set-test-provider-location gps --location 52.2297,21.0122; } >/dev/null &
  probe mock_location "$tests#mockLocationDelivered"
  wait
fi
if part links; then
  quiet resetEvents    # without -W: up to Android 10, it waits forever for an activity that ends at once
  sh_ am start -a android.intent.action.VIEW -d droidcrateprobe://open/42 >/dev/null; sleep 2
  probe deep_link "$tests#deepLinkDelivered"
  quiet resetEvents
  sh_ am start -a android.intent.action.VIEW -d droidcrateprobe://open/42 -p $pkg >/dev/null; sleep 2
  probe deep_link_with_pkg "$tests#deepLinkDelivered"
fi
if part network; then
  quiet resetEvents
  sh_ am start -W -n $pkg/.MainActivity >/dev/null; sleep 2
  within 10 ./build/droidcrate-engine --instance "$dir" ip link set eth0 down; sleep 4
  within 10 ./build/droidcrate-engine --instance "$dir" ip link set eth0 up; sleep 4
  probe offline_toggle "$tests#networkLostRecorded"
fi
if part permissions; then
  for p in $location; do sh_ pm revoke $pkg "$p"; done; sleep 1
  probe permission_revoke "$tests#permissionRevoked"
  probe permission_dialog "$tests#permissionDialogShown"
  for p in $location; do sh_ pm grant $pkg "$p"; done
fi
if part tablet; then
  sh_ wm size 1600x2560; sh_ wm density 320; sleep 2
  probe tablet_size "$tests#tabletSizeApplied"
  sh_ wm size reset; sh_ wm density reset
fi
echo "$passed of $count passed"
