#pragma once
#define VALGRIND_MAKE_MEM_NOACCESS(p, s) do { (void)(p); (void)(s); } while (0)
#define VALGRIND_MAKE_MEM_UNDEFINED(p, s) do { (void)(p); (void)(s); } while (0)
#define VALGRIND_MAKE_MEM_DEFINED(p, s) do { (void)(p); (void)(s); } while (0)
