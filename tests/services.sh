# Runs inside Android: servicemanager, then a service with its clients, then Android's own tools.
#   services.sh PROGRAM
servicemanager & manager=$!
i=0; while ! service check manager > /dev/null 2>&1 && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
"$1"; echo "exit $?"
"$1" serve & server=$!
i=0; while ! service check dce.test.echo | grep -q ": found" && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
echo "--- service"
service list
service check dce.test.echo
service call dce.test.echo 1 s16 "hi" i32 2 i32 5 i32 6 d 1.5 i64 9
service call dce.test.echo 77
echo "--- dumpsys"
dumpsys -l
dumpsys dce.test.echo one two
kill $server; wait $server 2> /dev/null
sleep 0.2
service list
kill $manager; wait $manager 2> /dev/null
service check dce.test.echo > /dev/null 2>&1 & last=$!
sleep 0.3; kill $last 2> /dev/null && echo "without servicemanager, clients wait for it"
exit 0
