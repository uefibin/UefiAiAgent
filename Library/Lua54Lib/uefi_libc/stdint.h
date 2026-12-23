#pragma once

#include <Base.h>

typedef INT8    int8_t;
typedef UINT8   uint8_t;
typedef INT16   int16_t;
typedef UINT16  uint16_t;
typedef INT32   int32_t;
typedef UINT32  uint32_t;
typedef INT64   int64_t;
typedef UINT64  uint64_t;

typedef INTN    intptr_t;
typedef UINTN   uintptr_t;
typedef INT64   intmax_t;
typedef UINT64  uintmax_t;

#define INT8_MIN    (-128)
#define INT8_MAX    127
#define UINT8_MAX   0xFFU

#define INT16_MIN   (-32768)
#define INT16_MAX   32767
#define UINT16_MAX  0xFFFFU

#define INT32_MIN   (-2147483647 - 1)
#define INT32_MAX   2147483647
#define UINT32_MAX  0xFFFFFFFFU

#define INT64_MIN   (-9223372036854775807LL - 1)
#define INT64_MAX   9223372036854775807LL
#define UINT64_MAX  0xFFFFFFFFFFFFFFFFULL

#define SIZE_MAX    ((size_t)-1)
#define PTRDIFF_MIN INT64_MIN
#define PTRDIFF_MAX INT64_MAX
