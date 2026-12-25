# Runs inside Android: the vendor side's service manager, on the hwbinder device, and Android's tool that lists it.
hwservicemanager & manager=$!
sleep 0.5
lshal list --types=binderized -i -p -e 2> /dev/null | tr -s " " | sed "s/ $manager / PID /"
lshal debug android.hidl.manager@1.2::IServiceManager/default 2>&1 | head -3 | tr -s " \t"
kill $manager; wait $manager 2> /dev/null
exit 0
