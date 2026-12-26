#pragma once

struct timeval {
  long  tv_sec;
  long  tv_usec;
};

int tcc_uefi_gettimeofday (struct timeval *tv, void *tz);
#define gettimeofday tcc_uefi_gettimeofday
