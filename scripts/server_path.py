"""For Android 7 and 10, whose system server has compiled code without a class path: "&" means that Android doesn't check it.

With microG, one class of services.jar has a changed copy in RULE, which comes before it (google/build.sh). The compiler has to
know that, or it mixes parts of the old class into others. So services.jar is compiled for a class path with RULE, and then this
puts Android's "&" back.
"""
RULE = "/system/framework/droidcrate-google.jar"
KEY = b"\0classpath\0"


def knows_rule(odex):
    """Whether this compiled file was made with the changed class in view."""
    with open(odex, "rb") as f:
        return RULE.encode() in f.read(1 << 16)


def hide(odex):
    """Say "&", and keep what was there as the name of a setting that nobody asks for, so that the length stays."""
    with open(odex, "r+b") as f:
        data = f.read(1 << 16)
        at = data.index(KEY) + len(KEY)
        old = data[at:data.index(b"\0", at)]
        if RULE.encode() not in old:
            raise SystemExit("%s: the class path is %r" % (odex, old))
        f.seek(at)
        f.write(b"&\0" + old[3:] + b"\0\0")
