// The two things that ART uses of bionic's private header: where the thread's own words are, and which one is ART's.
#pragma once
#define TLS_SLOT_ART_THREAD_SELF 7
#define __get_tls() ({ void** __val; __asm__("mrs %0, tpidr_el0" : "=r"(__val)); __val; })
