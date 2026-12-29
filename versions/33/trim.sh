#!/bin/bash
# What Google's Android 12, 12L and 13 have only for the emulator or for tests, taken out of the unpacked files. Run by
# scripts/get-android.sh.
#   API=N versions/33/trim.sh FOLDER
set -euo pipefail
cd "$1"
rm -r system_ext/priv-app/{MultiDisplayProvider,EmulatorRadioConfig} system_ext/lib64/libemulator_multidisplay_jni.so
rm -f vendor/overlay/goldfish_overlay_connectivity_gsi.apk   # says that eth0 is no way into the internet
# Drivers and services that need the emulator's hardware: these stay, the others go
keep='audio.effect' screen=none
if (( API < 33 )); then keep+='|graphics.composer' screen='*graphics.composer@*'; fi    # Google's own service, which loads our driver
for f in vendor/etc/init/*.rc; do case "$(basename "$f")" in
  android.hardware.audio.service.rc|*clearkey*|*gatekeeper*|*health@*|*keymint*|*keymaster*|*thermal*|power-default.rc|vibrator-default.rc|*dumpstate*|boringssl_self_test.rc|$screen) ;;
  *) rm "$f";; esac; done
for f in vendor/etc/vintf/manifest/*.xml; do case "$(basename "$f")" in
  *audio@*|*clearkey*|*gatekeeper*|*health@*|*keymint*|*keymaster*|*secureclock*|*sharedsecret*|*thermal*|power-default.xml|*vibrator*|*dumpstate*|$screen) ;;
  *) rm "$f";; esac; done
perl -0pi -e "s/\\s*<hal format=\"\\w+\">\\s*<name>android.hardware.(?!($keep)<).*?<\\/hal>//sg" vendor/etc/vintf/manifest.xml
# What Android would tell apps about that hardware
cd vendor/etc/permissions
rm android.hardware.{bluetooth,bluetooth_le,fingerprint,identity_credential,wifi.direct,wifi.passpoint}.xml android.hardware.camera.*.xml
sed -i '' -E '/android.hardware.(telephony|bluetooth|location.gps|sensor.(ambient|baro|light|prox|rel|gyro))/d' handheld_core_hardware.xml
# What our drawing can do, instead of what the emulator's can: Vulkan 1.2 (0x402000), and nobody ran Google's tests on it
sed -i '' 's/version="4198400"/version="4202496"/' android.hardware.vulkan.version.xml
rm android.software.{vulkan,opengles}.deqp.level.xml
cd ../../..
sed -i '' -e '/ro.kernel.qemu/d' -e '/ranchu/d' vendor/build.prop
# Android has lists of the options that its Linux must have been built with, and shows an error if one is missing. Our
# engine isn't Linux, so there is one entry for its version, without options.
for f in system/etc/vintf/compatibility_matrix.*.xml; do
  level="${f#*matrix.}" level="${level%.xml}"
  [[ "$level" != device ]] || continue
  # Android 13 knows two interfaces for the screen. Ours is the newer one, and the list asks for the older one.
  (( API < 33 )) || perl -0pi -e 's/optional="false">(\s*<name>android.hardware.graphics.composer<)/optional="true">$1/' "$f"
  sed -i '' -e '/<kernel version=/,/<\/kernel>/d' -e "s/^<\/compatibility-matrix>/    <kernel version=\"6.6.0\" level=\"$level\"><\/kernel>\n&/" "$f"
done
