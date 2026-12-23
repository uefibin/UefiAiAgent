#pragma once

#include <Base.h>

typedef UINTN  size_t;
typedef INTN   ptrdiff_t;

#ifndef NULL
#define NULL  ((void *)0)
#endif

#ifndef offsetof
#define offsetof(type, member)  __builtin_offsetof (type, member)
#endif
