// Android 11's sound service. The one in Google's image is made for the emulator's sound card, and without one it crashes
// when something records. This one only publishes what Android's own library makes of a driver, and so of ours (audio.c).
#include <signal.h>
#include <stdio.h>
#include <string>

// From Android's libhidlbase.so, by the names they have there
void threads(size_t most, bool with_this_one) asm("_ZN7android8hardware22configureRpcThreadpoolEmb");
void serve() asm("_ZN7android8hardware17joinRpcThreadpoolEv");
int publish(const std::string &interface, const std::string &expected, const std::string &name)
    asm("_ZN7android8hardware40registerPassthroughServiceImplementationERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_S9_");

int main() {
    signal(SIGPIPE, SIG_IGN);
    threads(16, true);
    for (const char *what : {"android.hardware.audio@6.0::IDevicesFactory", "android.hardware.audio.effect@6.0::IEffectsFactory"})
        if (int error = publish(what, what, "default")) { fprintf(stderr, "%s: %d\n", what, error); return 1; }
    serve();
}
