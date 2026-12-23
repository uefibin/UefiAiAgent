#pragma once

#include <stddef.h>
#include <stdint.h>

#define EXIT_SUCCESS  0
#define EXIT_FAILURE  1
#define RAND_MAX      0x7FFF

void *malloc (size_t size);
void *calloc (size_t nmemb, size_t size);
void *realloc (void *ptr, size_t size);
void free (void *ptr);

void abort (void);
void exit (int status);
char *getenv (const char *name);
int system (const char *command);

double strtod (const char *nptr, char **endptr);
float strtof (const char *nptr, char **endptr);
long strtol (const char *nptr, char **endptr, int base);
unsigned long strtoul (const char *nptr, char **endptr, int base);
long long strtoll (const char *nptr, char **endptr, int base);
unsigned long long strtoull (const char *nptr, char **endptr, int base);

int abs (int j);
long labs (long j);
long long llabs (long long j);

int rand (void);
void srand (unsigned int seed);
