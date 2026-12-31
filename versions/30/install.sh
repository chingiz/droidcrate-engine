# What of ours goes where in Android 11. Run by scripts/install-parts.sh, in the folder with Android's files.
put "$version/init.droidcrate.rc" vendor/etc/init/hw/init.droidcrate.rc
put "$version/fstab.droidcrate" vendor/etc/fstab.droidcrate
# The screen: Google's service loads our driver. OpenGL ES: this image has no library for it that works without the emulator.
put "$drivers/hwcomposer2.droidcrate.so" vendor/lib64/hw/hwcomposer.droidcrate.so
put "$drivers/libGLES_swiftshader.so" vendor/lib64/egl/libGLES_swiftshader.so
for f in gralloc vulkan; do put "$drivers/$f.droidcrate.so" "vendor/lib64/hw/$f.droidcrate.so"; done
# Sound: a service and a card of our own (drivers/hal-service.cpp says why)
put "$drivers/droidcrate-hal" vendor/bin/hw/droidcrate-hal 755
put "$drivers/audio.primary.droidcrate.so" vendor/lib64/hw/audio.primary.droidcrate.so
# One library with both halves of the graphics memory. Android finds it by these names.
put "$drivers/mapper2.droidcrate.so" vendor/lib64/hw/android.hardware.graphics.mapper@2.0-impl-droidcrate.so
ln -sfh android.hardware.graphics.mapper@2.0-impl-droidcrate.so vendor/lib64/hw/android.hardware.graphics.allocator@2.0-impl-droidcrate.so
put "$version/vintf/droidcrate_memory.xml" vendor/etc/vintf/manifest/droidcrate_memory.xml
for f in features usb; do put "$phone/droidcrate_$f.xml" "vendor/etc/permissions/droidcrate_$f.xml"; done

# The phone that the window draws, with a cable to the network, see phone/build.sh
for f in Phone Bar Lan; do
  small="$(tr '[:upper:]' '[:lower:]' <<< "$f")"
  put "$phone/droidcrate-$small.apk" "product/overlay/Droidcrate$f/droidcrate-$small.apk"
done

# Apps see each other's folder names: hiding them takes mounts of their own for each app
grep -q app_data_isolation vendor/build.prop || printf '%s\n' persist.zygote.app_data_isolation=false >> vendor/build.prop
# Where the compiled core libraries are (scripts/precompile.py)
grep -q dalvik.vm.boot-image vendor/build.prop || echo "dalvik.vm.boot-image=/system/framework/boot.art:/system/framework/boot-conscrypt.art" >> vendor/build.prop
# These hold all start-up libraries, so apps have to be compiled for all of them, too. Google leaves the updatable ones out
sed -i '' "s|^\( *export DEX2OATBOOTCLASSPATH\) .*|\1 $(sed -n 's/^ *export BOOTCLASSPATH //p' init.environ.rc)|" init.environ.rc
# Notes about which files an app reads, to have them ready the next time: that takes a Linux kernel's tracing
sed -i '' 's/^ro.iorapd.enable=true/ro.iorapd.enable=false/' system/etc/prop.default
# Before Android 12 there is no command that says where the phone is
put "$top/tools/droidcrate-location" system/bin/droidcrate-location 755
put "$top/tools/droidcrate-tools.jar" system/framework/droidcrate-tools.jar

# Android allows these to its shell user, by group. Here all files belong to the person at the Mac. (run-as itself
# refuses other users.)
chmod o+x system/bin/run-as system/bin/simpleperf_app_runner
