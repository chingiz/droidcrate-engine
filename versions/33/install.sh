# What of ours goes where in Android 12, 12L and 13. Run by scripts/install-parts.sh, in the folder with Android's files.
put "$version/init.droidcrate.rc" vendor/etc/init/hw/init.droidcrate.rc
put "$version/fstab.droidcrate" vendor/etc/fstab.droidcrate
if (( API == 33 )); then
  put "$version/droidcrate-display.rc" vendor/etc/init/droidcrate-display.rc
  put "$drivers/droidcrate-display" vendor/bin/hw/droidcrate-display 755
  put "$version/vintf/droidcrate_screen.xml" vendor/etc/vintf/manifest/droidcrate_screen.xml
else    # for Google's service for the screen
  put "$drivers/hwcomposer2.droidcrate.so" vendor/lib64/hw/hwcomposer.droidcrate.so
  put "$phone/droidcrate-cable.apk" product/overlay/DroidcrateCable/droidcrate-cable.apk    # apps may use the network
  put "$phone/droidcrate-bar.apk" product/overlay/DroidcrateBar/droidcrate-bar.apk
fi
for f in gralloc vulkan; do put "$drivers/$f.droidcrate.so" "vendor/lib64/hw/$f.droidcrate.so"; done
# One library with both halves of the graphics memory. Android finds it by these names.
put "$drivers/mapper2.droidcrate.so" vendor/lib64/hw/android.hardware.graphics.mapper@2.0-impl-droidcrate.so
ln -sfh android.hardware.graphics.mapper@2.0-impl-droidcrate.so vendor/lib64/hw/android.hardware.graphics.allocator@2.0-impl-droidcrate.so
put "$version/vintf/droidcrate_memory.xml" vendor/etc/vintf/manifest/droidcrate_memory.xml
for f in features usb; do put "$phone/droidcrate_$f.xml" "vendor/etc/permissions/droidcrate_$f.xml"; done

if (( API == 33 )); then    # Android 12 has an older kind of camera driver, see scripts/install-parts.sh
  put "$camera/droidcrate-camera" vendor/bin/hw/droidcrate-camera 755
  put "$version/droidcrate-camera.rc" vendor/etc/init/droidcrate_camera.rc
  put "$camera/droidcrate_camera.xml" vendor/etc/vintf/manifest/droidcrate_camera.xml
  put "$camera/droidcrate_camera_features.xml" vendor/etc/permissions/droidcrate_camera_features.xml
  put "$camera/media_profiles_V1_0.xml" vendor/etc/media_profiles_V1_0.xml
fi

# The phone that the window draws: its screen has round corners, and a held power button opens the power menu
put "$phone/droidcrate-phone.apk" product/overlay/DroidcratePhone/droidcrate-phone.apk
# Android's camera app: picture at the top, buttons above Android's own (see phone/build.sh)
put "$phone/droidcrate-camera-app.apk" product/overlay/DroidcrateCameraApp/droidcrate-camera-app.apk

# Where the compiled core libraries are (scripts/precompile.py). Android 14 and newer look there by themselves.
first=framework-adservices; if (( API < 33 )); then first=framework-appsearch; fi
grep -q dalvik.vm.boot-image vendor/build.prop || echo "dalvik.vm.boot-image=/system/framework/boot.art:/system/framework/boot-$first.art" >> vendor/build.prop
# Compile apps with the compiler that is there: the emulator has it for 32 bits as well, and prefers that
grep -q dex2oat64.enabled vendor/build.prop || echo "dalvik.vm.dex2oat64.enabled=true" >> vendor/build.prop

# Without a sound card, Android 12's sound service crashes as soon as something records. This gives it a microphone of its own.
if (( API == 31 )); then
  grep -q simulate_input vendor/build.prop || echo "ro.boot.audio.tinyalsa.simulate_input=1" >> vendor/build.prop
fi

# Android allows these to its shell user, by group. Here all files belong to the person at the Mac. (run-as itself
# refuses other users.)
chmod o+x system/bin/run-as system/bin/simpleperf_app_runner
