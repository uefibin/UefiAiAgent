#pragma once

#include <stddef.h>
#include <stdarg.h>

#define EOF     (-1)
#define BUFSIZ  1024

typedef struct _uefi_file {
  int  dummy;
} FILE;

extern FILE  *stdin;
extern FILE  *stdout;
extern FILE  *stderr;

int vsnprintf (char *str, size_t size, const char *format, va_list ap);
int snprintf (char *str, size_t size, const char *format, ...);
int sprintf (char *str, const char *format, ...);
int fprintf (FILE *stream, const char *format, ...);
int fputs (const char *s, FILE *stream);
size_t fwrite (const void *ptr, size_t size, size_t nmemb, FILE *stream);
int fflush (FILE *stream);

FILE *fopen (const char *pathname, const char *mode);
FILE *freopen (const char *pathname, const char *mode, FILE *stream);
int fclose (FILE *stream);
size_t fread (void *ptr, size_t size, size_t nmemb, FILE *stream);
int getc (FILE *stream);
int ungetc (int c, FILE *stream);
int ferror (FILE *stream);
int feof (FILE *stream);
void clearerr (FILE *stream);
