#include <jni.h>
#include <string>
#include <vector>

struct Counter {
    int value;
    std::string name;
    std::vector<int> all;
};
static Counter counter{0, "droidcrate", {}};

__attribute__((noinline)) static int next(Counter &c, int by) {
    int before = c.value;
    c.value = before + by;  // a breakpoint here
    c.all.push_back(c.value);
    return c.value;
}
__attribute__((noinline)) int twice(int n) { return n * 2; }

__attribute__((noinline)) static void third(int *where) { *where = 1; asm(""); }
__attribute__((noinline)) static void second(int *where) { third(where); asm(""); }
__attribute__((noinline)) static void first(int *where) { second(where); asm(""); }

extern "C" JNIEXPORT jint JNICALL Java_dce_cpp_Main_count(JNIEnv *, jclass, jint by) {
    int now = next(counter, by);
    return now + twice(0);
}
extern "C" JNIEXPORT void JNICALL Java_dce_cpp_Main_crash(JNIEnv *, jclass) { first(nullptr); }
