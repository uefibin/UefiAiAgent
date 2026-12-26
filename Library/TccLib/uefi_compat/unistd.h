#pragma once

#include <stddef.h>
#include <stdint.h>

typedef intptr_t  ssize_t;

#ifndef SEEK_SET
#define SEEK_SET  0
#define SEEK_CUR  1
#define SEEK_END  2
#endif

ssize_t tcc_uefi_read (int fd, void *buf, size_t count);
ssize_t tcc_uefi_write (int fd, const void *buf, size_t count);
int     tcc_uefi_close (int fd);
long    tcc_uefi_lseek (int fd, long offset, int whence);
int     tcc_uefi_unlink (const char *pathname);
char   *tcc_uefi_getcwd (char *buf, size_t size);

#define read    tcc_uefi_read
#define write   tcc_uefi_write
#define close   tcc_uefi_close
#define lseek   tcc_uefi_lseek
#define unlink  tcc_uefi_unlink
#define getcwd  tcc_uefi_getcwd
