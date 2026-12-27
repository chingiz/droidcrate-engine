# Runs inside a started Android: a service of our own with its clients, then Android's own tools.
#   services.sh PROGRAM
"$1" 2> /dev/null; echo "exit $?"
"$1" serve & server=$!
i=0; while ! service check dce.test.echo | grep -q ": found" && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
echo "--- service"
service list 2> /dev/null | grep -E "dce.test|^[0-9]+.manager:" | cut -f 2
service check dce.test.echo
service call dce.test.echo 1 s16 "hi" i32 2 i32 5 i32 6 d 1.5 i64 9
service call dce.test.echo 77
echo "--- dumpsys"
dumpsys -l | grep dce.test
dumpsys dce.test.echo one two
kill $server; wait $server 2> /dev/null
sleep 0.2
service check dce.test.echo
exit 0
