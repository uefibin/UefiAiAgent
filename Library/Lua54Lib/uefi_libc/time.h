#pragma once

#include <stddef.h>
#include <stdint.h>

typedef int64_t  time_t;
typedef int64_t  clock_t;

#define CLOCKS_PER_SEC  ((clock_t)1000)

struct tm {
  int  tm_sec;
  int  tm_min;
  int  tm_hour;
  int  tm_mday;
  int  tm_mon;
  int  tm_year;
  int  tm_wday;
  int  tm_yday;
  int  tm_isdst;
};

time_t time (time_t *timer);
clock_t clock (void);
double difftime (time_t end, time_t beginning);
time_t mktime (struct tm *timeptr);
struct tm *gmtime (const time_t *timer);
struct tm *localtime (const time_t *timer);
size_t strftime (char *s, size_t maxsize, const char *format, const struct tm *timeptr);
