#!/bin/bash
# What Google's Android 11 has only for the emulator or for tests, taken out of the unpacked files. Run by
# scripts/get-android.sh.
#   API=N versions/30/trim.sh FOLDER
set -euo pipefail
cd "$1"
rm -r system_ext/priv-app/{MultiDisplayProvider,EmulatorRadioConfig} system_ext/lib64/libemulator_multidisplay_jni.so
# Drivers and services that need the emulator's hardware: these stay, the others go. The one for the screen is Google's own
# service, which loads our driver.
for f in vendor/etc/init/*.rc; do case "$(basename "$f")" in
  *graphics.composer@*|*media.omx@*|*clearkey*|*gatekeeper*|*health@*|*keymaster*|*thermal*|power-default.rc|vibrator-default.rc|*dumpstate*|boringssl_self_test.rc) ;;
  *) rm "$f";; esac; done
rm vendor/etc/init/hw/init.ranchu.rc
for f in vendor/etc/vintf/manifest/*.xml; do case "$(basename "$f")" in
  *audio@*|*clearkey*|*gatekeeper*|*health@*|*keymaster*|*thermal*|power-default.xml|*vibrator*|*dumpstate*) ;;
  *) rm "$f";; esac; done
perl -0pi -e 's/\s*<hal format="\w+">\s*<name>android.hardware.(?!(audio.effect|graphics.composer|media.omx)<).*?<\/hal>//sg' vendor/etc/vintf/manifest.xml
# What Android would tell apps about that hardware
cd vendor/etc/permissions
rm android.hardware.{bluetooth,bluetooth_le,fingerprint,wifi.direct,wifi.passpoint}.xml android.hardware.camera.*.xml
sed -i '' -E '/android.hardware.(camera|telephony|bluetooth|location.gps|sensor.(ambient|baro|light|prox|rel|gyro|hinge))/d' handheld_core_hardware.xml
# What our drawing can do, instead of what the emulator's can: Vulkan 1.2 (0x402000), and nobody ran Google's tests on it
sed -i '' 's/version="4198400"/version="4202496"/' android.hardware.vulkan.version.xml
rm android.software.vulkan.deqp.level.xml
cd ../../..
# Android has lists of the options that its Linux must have been built with, and shows an error if one is missing. Our
# engine isn't Linux, so there is one entry for its version, without options.
for f in system/etc/vintf/compatibility_matrix.*.xml; do
  level="${f#*matrix.}" level="${level%.xml}"
  [[ "$level" != device && "$level" != legacy ]] || continue
  sed -i '' -e '/<kernel version=/,/<\/kernel>/d' -e "s/^<\/compatibility-matrix>/    <kernel version=\"6.6.0\" level=\"$level\"><\/kernel>\n&/" "$f"
done
