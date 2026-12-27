// The one thing that SwiftShader uses of Android's String8
#pragma once
#include <stdarg.h>
#include <stdio.h>
namespace android {
struct String8 {
    char text[1024];
    static String8 formatV(const char *format, va_list list) { String8 s; vsnprintf(s.text, sizeof s.text, format, list); return s; }
    const char *string() const { return text; }
};
}
