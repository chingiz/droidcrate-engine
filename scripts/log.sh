#!/bin/bash
# Show what the last program run with scripts/art.sh wrote to Android's log.
# Android's log library also writes to /dev/pmsg0; scripts/art.sh puts a plain file there.
exec python3 -I - "$(dirname "$0")/../rootfs-35/dev/pmsg0" <<'PY'
import struct, sys
data = open(sys.argv[1], 'rb').read(); at = 0
while at + 7 <= len(data):
    magic, size, uid, pid = struct.unpack_from('<BHHH', data, at)          # android_pmsg_log_header_t
    if magic != 0x6c or size < 19: break
    log, tid, sec, nsec = struct.unpack_from('<BHII', data, at + 7)        # android_log_header_t
    body = data[at + 18:at + size]; at += size
    if log == 2 or len(body) < 2: continue                                 # binary events
    tag, _, text = body[1:].partition(b'\0')
    print(f"{'??VDIWEFS'[min(body[0], 8)]} {tid:5} {tag.decode(errors='replace')}: {text.rstrip(bytes(1)).decode(errors='replace')}")
PY
