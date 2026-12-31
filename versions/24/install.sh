# What of ours goes where in Android 7. Run by scripts/install-parts.sh, in the folder with Android's files.
for f in init.droidcrate.rc ueventd.droidcrate.rc fstab.droidcrate; do put "$version/$f" "$f"; done
for f in gralloc hwcomposer audio.primary; do put "$drivers/$f.droidcrate.so" "system/vendor/lib64/hw/$f.droidcrate.so"; done
put "$drivers/libGLES_swiftshader.so" system/vendor/lib64/egl/libGLES_swiftshader.so
put "$phone/droidcrate_features.xml" system/etc/permissions/droidcrate_features.xml
# A phone with a cable, see phone/build.sh
put "$phone/droidcrate-ethernet.apk" system/vendor/overlay/droidcrate-ethernet.apk
put "$phone/droidcrate-clock.apk" system/vendor/overlay/droidcrate-clock.apk
# Android allows this to its shell user, by group. Here all files belong to the person at the Mac.
chmod o+x system/bin/run-as
# Google's settings are for a phone of 2010: 48 MB for each app
sed -i '' -E 's/^(dalvik\.vm\.heapgrowthlimit)=.*/\1=192m/; s/^(dalvik\.vm\.heapsize)=.*/\1=512m/; s/^(dalvik\.vm\.heapstartsize)=.*/\1=8m/; s/^(dalvik\.vm\.heapmaxfree)=.*/\1=8m/' system/build.prop
# Before Android 12 there is no command that says where the phone is
put "$top/tools/droidcrate-location" system/bin/droidcrate-location 755
# Before Android 9 a network with fixed addresses has no proxy of its own
put "$top/tools/droidcrate-proxy" system/bin/droidcrate-proxy 755
put "$top/tools/droidcrate-tools.jar" system/framework/droidcrate-tools.jar
# Its H.264 encoder crashed
python3 -I "$version/fix-encoder.py" system/lib64
