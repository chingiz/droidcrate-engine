// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
// ART's OpenjdkJvm.cc includes "../../libcore/ojluni/src/main/native/jvm.h" and defines the functions itself;
// only these few names are used from it.
#pragma once
#include <jni.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/socket.h>
#define JVM_EEXIST (-100)
#define JVM_O_DELETE 0x10000
extern "C" {
JNIEXPORT int jio_vsnprintf(char* str, size_t count, const char* fmt, va_list args);
JNIEXPORT int jio_snprintf(char* str, size_t count, const char* fmt, ...);
JNIEXPORT int jio_fprintf(FILE* fp, const char* fmt, ...);
JNIEXPORT int jio_vfprintf(FILE* fp, const char* fmt, va_list args);
}
