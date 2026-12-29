# What of ours goes where in Android 14. Run by scripts/install-parts.sh, in the folder with Android's files.
put "$version/init.droidcrate.rc" vendor/etc/init/hw/init.droidcrate.rc
put "$version/fstab.droidcrate" vendor/etc/fstab.droidcrate
put "$version/droidcrate-display.rc" vendor/etc/init/droidcrate-display.rc
put "$drivers/droidcrate-display" vendor/bin/hw/droidcrate-display 755
for f in gralloc vulkan; do put "$drivers/$f.droidcrate.so" "vendor/lib64/hw/$f.droidcrate.so"; done
ln -sfh gralloc.droidcrate.so vendor/lib64/hw/mapper.droidcrate.so    # one library with both doors
for f in "$version"/vintf/*.xml; do put "$f" "vendor/etc/vintf/manifest/$(basename "$f")"; done
for f in features usb; do put "$phone/droidcrate_$f.xml" "vendor/etc/permissions/droidcrate_$f.xml"; done

put "$camera/droidcrate-camera" vendor/bin/hw/droidcrate-camera 755
put "$version/droidcrate-camera.rc" vendor/etc/init/droidcrate_camera.rc
put "$camera/droidcrate_camera.xml" vendor/etc/vintf/manifest/droidcrate_camera.xml
put "$camera/droidcrate_camera_features.xml" vendor/etc/permissions/droidcrate_camera_features.xml
put "$camera/media_profiles_V1_0.xml" vendor/etc/media_profiles_V1_0.xml

# The phone that the window draws: its screen has round corners, and a held power button opens the power menu
put "$phone/droidcrate-phone.apk" product/overlay/DroidcratePhone/droidcrate-phone.apk
# Android's camera app: picture at the top, buttons above Android's own (see phone/build.sh)
put "$phone/droidcrate-camera-app.apk" product/overlay/DroidcrateCameraApp/droidcrate-camera-app.apk

# The service behind the lock screen first waits 5 seconds for a newer driver, which this image doesn't have. Until then
# Android can't reach it, and the program that sets a new Android up needs it: Android would crash and start again.
put "$tools/droidcrate-nowait.so" system/lib64/droidcrate-nowait.so
grep -q nowait system/etc/init/gatekeeperd.rc || echo "    setenv LD_PRELOAD /system/lib64/droidcrate-nowait.so" >> system/etc/init/gatekeeperd.rc

# Android allows these to its shell user, by group. Here all files belong to the person at the Mac. (run-as itself
# refuses other users.)
chmod o+x system/bin/run-as system/bin/simpleperf_app_runner
