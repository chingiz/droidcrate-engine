#!/bin/bash
# What Google's Android 10 has only for the emulator or for tests, taken out of the unpacked files. Run by
# scripts/get-android.sh.
#   API=N versions/29/trim.sh FOLDER
set -euo pipefail
cd "$1"
# Drivers and services that need the emulator's hardware: these stay, the others go. Google's services for the screen, the
# graphics memory and sound load our drivers.
for f in vendor/etc/init/*.rc; do case "$(basename "$f")" in
  *audio@*|*configstore*|*clearkey*|*gatekeeper*|*graphics*|*health@*|*keymaster*|*media.omx@*|*thermal*|vndservicemanager.rc) ;;
  *) rm "$f";; esac; done
rm vendor/etc/init/hw/init.ranchu.rc vendor/lib64/hw/{audio.primary.goldfish*,camera.*,fingerprint.*,gps.*,gralloc.{goldfish*,ranchu},hwcomposer.*,sensors.*,vulkan.*}.so
# (and the core libraries, compiled in a second way that only a test of Google's uses)
rm vendor/lib64/egl/*_{emulation,swiftshader}.so system/framework/apex*.vdex system/framework/arm64/apex*
perl -0pi -e 's/\s*<hal format="\w+">\s*<name>android.hardware.(?!(audio|audio.effect|configstore|drm|gatekeeper|graphics.\w+|health|keymaster|media.omx|thermal)<).*?<\/hal>//sg;
  s/\s*<version>1.0<\/version>\s*(<interface>\s*<name>I(Crypto|Drm)Factory<\/name>\s*<instance>default<\/instance>\s*<\/interface>\s*)+//sg; s/\s*<fqname>[^<]*widevine<\/fqname>//g' vendor/manifest.xml
# There are only 64-bit programs, but its list of services has the 32-bit half, too
perl -0pi -e 's/\nservice zygote_secondary.*//s' init.zygote64_32.rc
# What Android would tell apps about that hardware
cd vendor/etc/permissions
rm android.hardware.{fingerprint,wifi.direct}.xml android.hardware.camera.*.xml
sed -i '' -E '/android.hardware.(camera|telephony|location.gps|sensor.(ambient|baro|light|prox|rel|gyro))/d' handheld_core_hardware.xml
# What our drawing can do, instead of what the emulator's can: Vulkan 1.2 (0x402000)
sed -i '' 's/version="4198400"/version="4202496"/' android.hardware.vulkan.version.xml
cd ../../..
# Android has lists of the options that its Linux must have been built with, and shows an error if one is missing. Our
# engine isn't Linux, so there is one entry for its version, without options.
for f in system/etc/vintf/compatibility_matrix.*.xml; do
  [[ "$f" != *.device.xml ]] || continue
  sed -i '' -e '/<kernel version=/,/<\/kernel>/d' -e "s/^<\/compatibility-matrix>/    <kernel version=\"6.6.0\"><\/kernel>\n&/" "$f"
done
