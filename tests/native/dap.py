"""Debug tests/native with Android Studio's lldb, by the protocol that editors speak to its lldb-dap. For scripts/test-lldb.sh:

    python3 -I dap.py LLDB-DAP URL PID SYMBOLS SOURCE [stop]        prints ok or FAIL for each step; stop: only end the app
"""
import json
import queue
import subprocess
import sys
import threading
import time

program, url, pid, symbols, source = sys.argv[1:6]
dap = subprocess.Popen([program], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
came, events, number, failed = queue.Queue(), [], 0, False


def read():
    while True:
        length = 0
        while (line := dap.stdout.readline().strip()):
            if line.lower().startswith(b"content-length:"):
                length = int(line.split(b":")[1])
        if not length:
            came.put(None)
            return
        came.put(json.loads(dap.stdout.read(length)))


def take(end):
    message = came.get(timeout=max(0.01, end - time.time()))
    if message is None:
        raise EOFError("lldb-dap ended: " + dap.stderr.read().decode(errors="replace")[-600:])
    if message["type"] == "event":
        events.append(message)
    print("<", json.dumps(message)[:700], file=sys.stderr)
    return message


def send(command, **arguments):
    global number
    number += 1
    data = json.dumps({"seq": number, "type": "request", "command": command, "arguments": arguments}).encode()
    print(">", data.decode()[:500], file=sys.stderr)
    dap.stdin.write(b"Content-Length: %d\r\n\r\n%s" % (len(data), data))
    dap.stdin.flush()
    return number


def answer(to, seconds=60):
    end = time.time() + seconds
    while True:
        message = take(end)
        if message["type"] == "response" and message["request_seq"] == to:
            if not message["success"]:
                raise RuntimeError(message.get("message") or json.dumps(message.get("body")))
            return message.get("body") or {}


def ask(command, **arguments):
    return answer(send(command, **arguments))


def wait(event, seconds=60):
    """The next event of this kind, also one that came already."""
    end = time.time() + seconds
    while True:
        for i, message in enumerate(events):
            if message["event"] == event:
                del events[:i + 1]
                return message.get("body") or {}
        take(end)


def go(command, **arguments):
    """Let it run, up to its next stop."""
    end = time.time() + 0.3     # what lldb-dap still has to say about the stop before
    try:
        while True:
            take(end)
    except queue.Empty:
        events.clear()
    ask(command, **arguments)
    return wait("stopped")


def check(what, good, saw=""):
    global failed
    failed |= not good
    print(("ok    " if good else "FAIL  ") + what + ("" if good else ": " + str(saw)[:300]))


def top(thread):
    return ask("stackTrace", threadId=thread, startFrame=0, levels=1)["stackFrames"][0]


def values(frame):
    found = {}
    for scope in ask("scopes", frameId=frame)["scopes"][:1]:
        for v in ask("variables", variablesReference=scope["variablesReference"])["variables"]:
            found[v["name"]] = v
    return found


threading.Thread(target=read, daemon=True).start()
try:
    ask("initialize", adapterID="lldb-dap", clientID="test", linesStartAt1=True, columnsStartAt1=True, pathFormat="path")
    attach = send("attach", stopOnEntry=True, attachCommands=[
        "settings append target.exec-search-paths " + symbols, "platform select remote-android", "platform connect " + url,
        "process handle SIGSEGV SIGBUS -n false -p true -s false", "process attach -p " + pid])
    wait("initialized", 90)
    said = ask("setBreakpoints", source={"path": source}, breakpoints=[{"line": 13}])["breakpoints"]
    check("a place for the breakpoint", said and said[0]["verified"], said)
    ask("configurationDone")
    answer(attach)
    wait("stopped")
    threads = ask("threads")["threads"]
    check("attach: all threads stop", len(threads) > 8, len(threads))
    if sys.argv[6:] == ["stop"]:
        begin = time.time()
        ask("disconnect", terminateDebuggee=True)
        check("end the app", time.time() - begin < 3, "%.1f s" % (time.time() - begin))
        sys.exit(failed)
    stop = go("continue", threadId=threads[0]["id"])
    check("a breakpoint in C++", stop["reason"] == "breakpoint", stop)
    thread = stop["threadId"]
    frames = ask("stackTrace", threadId=thread, startFrame=0, levels=20)["stackFrames"]
    check("its callers, up to Java", any("Java_dce_cpp_Main_count" in f["name"] for f in frames), [f["name"] for f in frames])
    seen = values(frames[0]["id"])
    check("a variable", seen.get("by", {}).get("value") == "2", seen)
    check("a C++ string", "droidcrate" in ask("evaluate", expression="c.name", frameId=frames[0]["id"], context="watch")["result"])
    check("next line", go("next", threadId=thread)["reason"] == "step")
    frames = top(thread)
    check("it is one line further", frames["line"] == 14, frames)
    here = ask("scopes", frameId=frames["id"])["scopes"][0]["variablesReference"]
    now = ask("setVariable", variablesReference=here, name="before", value="1000")
    check("change a variable", now["value"] == "1000", now)
    go("next", threadId=thread)
    here = top(thread)["id"]
    now = ask("evaluate", expression="c.value", frameId=here, context="watch")["result"]
    check("and the app uses the new value", now == "1002", now)
    now = ask("evaluate", expression="twice(21)", frameId=here, context="watch")["result"]
    check("call a function of the app", now == "42", now)
    go("stepOut", threadId=thread)
    frames = top(thread)
    check("step out", "Java_dce_cpp_Main_count" in frames["name"], frames)
    go("next", threadId=thread)
    go("stepIn", threadId=thread)
    frames = top(thread)
    check("step into a function", "twice" in frames["name"], frames)
    ask("setBreakpoints", source={"path": source}, breakpoints=[])
    ask("setFunctionBreakpoints", breakpoints=[{"name": "twice"}])
    stop = go("continue", threadId=thread)
    frames = top(stop["threadId"])
    check("a breakpoint at a function", "twice" in frames["name"] and "breakpoint" in stop["reason"], frames)
    ask("setFunctionBreakpoints", breakpoints=[])
    ask("continue", threadId=stop["threadId"])
    time.sleep(0.5)
    ask("pause", threadId=stop["threadId"])
    check("pause while it runs", wait("stopped")["allThreadsStopped"])    # as "step", if lldb was just passing a breakpoint of its own
    ask("disconnect", terminateDebuggee=False)
    check("leave it", True)
except (queue.Empty, EOFError, RuntimeError, KeyError, IndexError, ValueError) as e:
    check("the session goes on to its end", False, type(e).__name__ + " " + str(e))
finally:
    dap.kill()
sys.exit(failed)
