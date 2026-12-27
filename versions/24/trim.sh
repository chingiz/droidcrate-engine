#!/bin/bash
# What Google's Android 7 has only for its emulator or for tests, taken out of the unpacked files. Run by scripts/get-android.sh.
#   versions/24/trim.sh FOLDER
set -euo pipefail
cd "$1"
rm init.{goldfish,ranchu}*.rc ueventd.{goldfish,ranchu}.rc fstab.{goldfish,ranchu}*
rm -r system/app/EmulatorSmokeTests
rm system/etc/init/rild.rc    # the emulator's modem
rm system/lib64/hw/{camera,fingerprint,gps,gralloc,sensors}.{goldfish,ranchu}*.so
# What Android would tell apps about that hardware
cd system/etc/permissions
rm android.hardware.{camera,fingerprint}.xml
sed -i '' -E '/android.hardware.(camera|telephony|location.gps|sensor.(ambient|baro|light|prox|rel|gyro))/d' handheld_core_hardware.xml
