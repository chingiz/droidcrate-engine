#!/bin/bash
# What Google's Android 15 or 16 has only for its emulator or for tests, taken out of the unpacked files. Run by scripts/get-android.sh.
#   versions/35/trim.sh FOLDER
set -euo pipefail
cd "$1"
rm vendor/apex/com.android.hardware.{authsecret,neuralnetworks,rebootescrow}.apex
if (( API == 36 )); then rm vendor/apex/com.android.hardware.{contexthub,threadnetwork-simulation-rcp,uwb}.apex; fi
rm -r system_ext/priv-app/{MultiDisplayProvider,EmulatorRadioConfig} system_ext/lib64/libemulator_multidisplay_jni.so
rm vendor/overlay/goldfish_overlay_connectivity_gsi.apk   # says that eth0 is no way into the internet
# Services that need the emulator's hardware: these stay, the others go
for f in vendor/etc/init/*.rc; do case "$(basename "$f")" in
  android.hardware.audio.service.rc|*clearkey*|*gatekeeper*|*health-service*|*keymint*|*thermal*|power-default.rc|vibrator-default.rc|dumpstate-default.rc|boringssl_self_test.rc) ;;
  *) rm "$f";; esac; done
for f in vendor/etc/vintf/manifest/*.xml; do case "$(basename "$f")" in
  *audio@7*|*clearkey*|*gatekeeper*|*health-service*|*keymint*|*secureclock*|*sharedsecret*|*thermal*|android.hardware.power.xml|*vibrator*|dumpstate-default.xml) ;;
  *) rm "$f";; esac; done
perl -0pi -e 's/\s*<hal format="aidl">\s*<name>android.hardware.radio.*?<\/hal>//sg' vendor/etc/vintf/manifest.xml
# What Android would tell apps about that hardware
cd vendor/etc/permissions
rm android.hardware.{bluetooth,bluetooth_le,identity_credential,wifi.direct,wifi.passpoint}.xml android.hardware.camera.*.xml extra_feature.xml
if (( API == 36 )); then rm android.hardware.{fingerprint.prebuilt,uwb}.xml; else rm android.hardware.{biometrics.face,fingerprint}.xml; fi
sed -i '' -E '/android.hardware.(telephony|bluetooth|location.gps|sensor.(ambient|baro|light|prox|rel|gyro))/d' handheld_core_hardware.xml
# What our drawing can do, instead of what the emulator's can: Vulkan 1.2 (0x402000), and nobody ran Google's tests on it
sed -i '' 's/version="4206592"/version="4202496"/; s/API version 1.3 (0x00403000)/API version 1.2 (0x00402000)/' android.hardware.vulkan.version.xml
rm android.software.{vulkan,opengles}.deqp.level.xml
cd ../../..
# This garbage collector needs a Linux feature that macOS doesn't have (userfaultfd)
sed -i '' 's/ro.dalvik.vm.enable_uffd_gc=true/ro.dalvik.vm.enable_uffd_gc=false/' product/etc/build.prop
sed -i '' -e '/ro.kernel.qemu/d' -e '/ranchu/d' vendor/build.prop
