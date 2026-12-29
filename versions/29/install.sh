# What of ours goes where in Android 10. Run by scripts/install-parts.sh, in the folder with Android's files.
put "$version/init.droidcrate.rc" vendor/etc/init/hw/init.droidcrate.rc
put "$version/fstab.droidcrate" vendor/etc/fstab.droidcrate
# Google's services for the screen and sound load our drivers. OpenGL ES: the same library as in Android 7 and 11
put "$drivers/hwcomposer2.droidcrate.so" vendor/lib64/hw/hwcomposer.droidcrate.so
put "$drivers/libGLES_swiftshader.so" vendor/lib64/egl/libGLES_swiftshader.so
for f in audio.primary gralloc vulkan; do put "$drivers/$f.droidcrate.so" "vendor/lib64/hw/$f.droidcrate.so"; done
# One library with both halves of the graphics memory, in the place of Google's two
put "$drivers/mapper2.droidcrate.so" vendor/lib64/hw/android.hardware.graphics.mapper@2.0-impl.so
ln -sfh android.hardware.graphics.mapper@2.0-impl.so vendor/lib64/hw/android.hardware.graphics.allocator@2.0-impl.so
for f in features usb; do put "$phone/droidcrate_$f.xml" "vendor/etc/permissions/droidcrate_$f.xml"; done

# The software codecs' service. init looks for it in packages with a number in their folder's name, as apexd makes them
put apex/com.android.media.swcodec/etc/init.rc system/etc/init/mediaswcodec.rc

# The phone that the window draws, with a cable to the network, see phone/build.sh
for f in Phone Bar Lan; do
  small="$(tr '[:upper:]' '[:lower:]' <<< "$f")"
  put "$phone/droidcrate-$small.apk" "system/product/overlay/Droidcrate$f/droidcrate-$small.apk"
done

# As much memory for apps as Android 11 gives them
sed -i '' -e '/^dalvik.vm.heap/d' -e '/^debug.stagefright.c2input/d' vendor/build.prop
printf '%s\n' dalvik.vm.heapstartsize=8m dalvik.vm.heapgrowthlimit=192m dalvik.vm.heapsize=512m dalvik.vm.heaptargetutilization=0.75 \
  dalvik.vm.heapminfree=512k dalvik.vm.heapmaxfree=8m >> vendor/build.prop
# Where videos get their pictures from: the way Android 12's image has. The other one forgets their size
echo debug.stagefright.c2inputsurface=-1 >> vendor/build.prop
# Before Android 12 there is no command that says where the phone is
put "$top/tools/droidcrate-location" system/bin/droidcrate-location 755
put "$top/tools/droidcrate-tools.jar" system/framework/droidcrate-tools.jar

# Android allows these to its shell user, by group. Here all files belong to the person at the Mac. (run-as itself
# refuses other users.)
chmod o+x system/bin/run-as system/bin/simpleperf_app_runner
