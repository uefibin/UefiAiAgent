#pragma once

#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* Distinct FILE type for TCC VFS/mem/UEFI-FS layer (avoids colliding with Lua54Lib). */
typedef struct _TCC_UEFI_FILE  TCC_UEFI_FILE;

extern TCC_UEFI_FILE  *tcc_uefi_stdout;
extern TCC_UEFI_FILE  *tcc_uefi_stderr;
extern TCC_UEFI_FILE  *tcc_uefi_stdin;

TCC_UEFI_FILE *tcc_uefi_fopen (const char *path, const char *mode);
TCC_UEFI_FILE *tcc_uefi_fdopen (int fd, const char *mode);
int            tcc_uefi_fclose (TCC_UEFI_FILE *fp);
size_t         tcc_uefi_fread (void *ptr, size_t size, size_t nmemb, TCC_UEFI_FILE *fp);
size_t         tcc_uefi_fwrite (const void *ptr, size_t size, size_t nmemb, TCC_UEFI_FILE *fp);
int            tcc_uefi_fseek (TCC_UEFI_FILE *fp, long offset, int whence);
long           tcc_uefi_ftell (TCC_UEFI_FILE *fp);
int            tcc_uefi_fflush (TCC_UEFI_FILE *fp);
int            tcc_uefi_fprintf (TCC_UEFI_FILE *fp, const char *fmt, ...);
int            tcc_uefi_vfprintf (TCC_UEFI_FILE *fp, const char *fmt, va_list ap);
int            tcc_uefi_fputs (const char *s, TCC_UEFI_FILE *fp);
int            tcc_uefi_fputc (int c, TCC_UEFI_FILE *fp);
int            tcc_uefi_getc (TCC_UEFI_FILE *fp);
int            tcc_uefi_fgetc (TCC_UEFI_FILE *fp);
int            tcc_uefi_ungetc (int c, TCC_UEFI_FILE *fp);
int            tcc_uefi_ferror (TCC_UEFI_FILE *fp);
int            tcc_uefi_feof (TCC_UEFI_FILE *fp);
int            tcc_uefi_remove (const char *path);
int            tcc_uefi_printf (const char *fmt, ...);
int            tcc_uefi_puts (const char *s);
int            tcc_uefi_putchar (int c);
int            tcc_uefi_vsnprintf (char *str, size_t size, const char *fmt, va_list ap);
int            tcc_uefi_snprintf (char *str, size_t size, const char *fmt, ...);
int            tcc_uefi_sprintf (char *str, const char *fmt, ...);

char          *tcc_uefi_realpath (const char *path, char *resolved);
void           tcc_uefi_qsort (void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *));
long double    tcc_uefi_strtold (const char *nptr, char **endptr);
double         tcc_uefi_ldexpl (double x, int exp);
int            tcc_uefi_strcasecmp (const char *a, const char *b);
int            tcc_uefi_strncasecmp (const char *a, const char *b, size_t n);
void           tcc_uefi_exit (int status);
void           tcc_uefi_abort (void);
char          *tcc_uefi_getenv (const char *name);

/* Redirect libc symbols used inside TccCoreUnit.c (src/libtcc.c) */
#define FILE          TCC_UEFI_FILE
#undef stdin
#undef stdout
#undef stderr
#define stdin         tcc_uefi_stdin
#define stdout        tcc_uefi_stdout
#define stderr        tcc_uefi_stderr

#define fopen         tcc_uefi_fopen
#define fdopen        tcc_uefi_fdopen
#define fclose        tcc_uefi_fclose
#define fread         tcc_uefi_fread
#define fwrite        tcc_uefi_fwrite
#define fseek         tcc_uefi_fseek
#define ftell         tcc_uefi_ftell
#define fflush        tcc_uefi_fflush
#define fprintf       tcc_uefi_fprintf
#define vfprintf      tcc_uefi_vfprintf
#define fputs         tcc_uefi_fputs
#define fputc         tcc_uefi_fputc
#define putc          tcc_uefi_fputc
#define getc          tcc_uefi_getc
#define fgetc         tcc_uefi_fgetc
#define ungetc        tcc_uefi_ungetc
#define ferror        tcc_uefi_ferror
#define feof          tcc_uefi_feof
#define remove        tcc_uefi_remove
#define printf        tcc_uefi_printf
#define puts          tcc_uefi_puts
#define putchar       tcc_uefi_putchar
#define vsnprintf     tcc_uefi_vsnprintf
#define snprintf      tcc_uefi_snprintf
#define sprintf       tcc_uefi_sprintf

#define realpath      tcc_uefi_realpath
#define qsort         tcc_uefi_qsort
#define strtold       tcc_uefi_strtold
#define ldexpl        tcc_uefi_ldexpl
#define strcasecmp    tcc_uefi_strcasecmp
#define strncasecmp   tcc_uefi_strncasecmp
#define exit          tcc_uefi_exit
#define abort         tcc_uefi_abort
#define getenv        tcc_uefi_getenv
#define alloca        __builtin_alloca

/* Provide dummy SEEK_* if not yet defined */
#ifndef SEEK_SET
#define SEEK_SET      0
#define SEEK_CUR      1
#define SEEK_END      2
#endif

/* Ensure sscanf/strtok/atoi aren't missing if referenced */
#define strlwr(s)     (s)
#define atoi(s)       ((int)strtol((s), NULL, 10))
