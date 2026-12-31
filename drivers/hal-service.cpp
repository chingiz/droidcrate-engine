// For Android 11, whose image has these services only for the emulator's hardware: its sound service crashes without the
// emulator's sound card when something records, and its camera service knows only the emulator's cameras. This one only
// publishes what Android's own libraries make of a driver, and so of ours (audio.c, ../camera/hal3.cpp).
//   droidcrate-hal NAME INTERFACE...
#include <signal.h>
#include <stdio.h>
#include <string>

// From Android's libhidlbase.so, by the names they have there
void threads(size_t most, bool with_this_one) asm("_ZN7android8hardware22configureRpcThreadpoolEmb");
void serve() asm("_ZN7android8hardware17joinRpcThreadpoolEv");
int publish(const std::string &interface, const std::string &expected, const std::string &name)
    asm("_ZN7android8hardware40registerPassthroughServiceImplementationERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_S9_");

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    threads(16, true);
    for (int i = 2; i < argc; i++)
        if (int error = publish(argv[i], argv[i], argv[1])) { fprintf(stderr, "%s: %d\n", argv[i], error); return 1; }
    serve();
}
