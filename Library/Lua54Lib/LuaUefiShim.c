/** @file
  Freestanding UEFI libc + minimal IEEE-754 libm shim for embedded Lua 5.4.7.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>
#include <float.h>
#include <errno.h>
#include <ctype.h>
#include <locale.h>
#include <signal.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

/* Required by CLANGPDB X64 when linking SSE2 floating-point code with /NODEFAULTLIB. */
__attribute__((used)) int  _fltused = 1;
int  errno    = 0;

static FILE  gStdinObj  = { 0 };
static FILE  gStdoutObj = { 1 };
static FILE  gStderrObj = { 2 };

FILE  *stdin  = &gStdinObj;
FILE  *stdout = &gStdoutObj;
FILE  *stderr = &gStderrObj;

/* Optional panic callback registered by ToolLua.c so abort() never freezes firmware. */
static void (*gAbortHook)(void) = NULL;

void
LuaUefiSetAbortHook (
  void (*Hook)(void)
  )
{
  volatile int  keep_fltused = _fltused;
  (void)keep_fltused;
  gAbortHook = Hook;
}

/* =========================================================================
 * Memory allocation (16-byte aligned header storing allocation size)
 * ========================================================================= */

typedef struct {
  UINT64  Size;
  UINT64  Magic;
} LUA_ALLOC_HDR;

#define LUA_ALLOC_MAGIC  0x4C55413534414C4CULL

void *
malloc (
  size_t  size
  )
{
  LUA_ALLOC_HDR  *hdr;
  UINTN          total;

  if (size == 0) {
    size = 1;
  }

  if (size > ((size_t)SIZE_MAX - sizeof (LUA_ALLOC_HDR))) {
    return NULL;
  }

  total = sizeof (LUA_ALLOC_HDR) + size;
  hdr   = (LUA_ALLOC_HDR *)AllocatePool (total);
  if (hdr == NULL) {
    return NULL;
  }

  hdr->Size  = (UINT64)size;
  hdr->Magic = LUA_ALLOC_MAGIC;
  return (void *)(hdr + 1);
}

void *
calloc (
  size_t  nmemb,
  size_t  size
  )
{
  size_t  total;
  void    *ptr;

  if ((nmemb != 0) && (size > ((size_t)SIZE_MAX / nmemb))) {
    return NULL;
  }

  total = nmemb * size;
  ptr   = malloc (total);
  if (ptr != NULL) {
    SetMem (ptr, (total == 0) ? 1 : total, 0);
  }

  return ptr;
}

void
free (
  void  *ptr
  )
{
  LUA_ALLOC_HDR  *hdr;

  if (ptr == NULL) {
    return;
  }

  hdr = ((LUA_ALLOC_HDR *)ptr) - 1;
  if (hdr->Magic == LUA_ALLOC_MAGIC) {
    hdr->Magic = 0;
    FreePool (hdr);
  }
}

void *
realloc (
  void    *ptr,
  size_t  size
  )
{
  LUA_ALLOC_HDR  *oldHdr;
  size_t         oldSize;
  void           *newPtr;
  size_t         copyLen;

  if (ptr == NULL) {
    return malloc (size);
  }

  if (size == 0) {
    free (ptr);
    return NULL;
  }

  oldHdr = ((LUA_ALLOC_HDR *)ptr) - 1;
  if (oldHdr->Magic != LUA_ALLOC_MAGIC) {
    return NULL;
  }

  oldSize = (size_t)oldHdr->Size;
  if (size <= oldSize) {
    oldHdr->Size = (UINT64)size;
    return ptr;
  }

  newPtr = malloc (size);
  if (newPtr == NULL) {
    return NULL;
  }

  copyLen = (oldSize < size) ? oldSize : size;
  CopyMem (newPtr, ptr, copyLen);
  free (ptr);
  return newPtr;
}

/* =========================================================================
 * Memory & string routines
 * ========================================================================= */

void *
memcpy (
  void        *dest,
  const void  *src,
  size_t      n
  )
{
  if ((n > 0) && (dest != NULL) && (src != NULL)) {
    CopyMem (dest, src, n);
  }

  return dest;
}

void *
memmove (
  void        *dest,
  const void  *src,
  size_t      n
  )
{
  if ((n > 0) && (dest != NULL) && (src != NULL)) {
    CopyMem (dest, src, n);
  }

  return dest;
}

void *
memset (
  void    *s,
  int     c,
  size_t  n
  )
{
  if ((n > 0) && (s != NULL)) {
    SetMem (s, n, (UINT8)c);
  }

  return s;
}

int
memcmp (
  const void  *s1,
  const void  *s2,
  size_t      n
  )
{
  if (n == 0) {
    return 0;
  }

  return (int)CompareMem (s1, s2, n);
}

void *
memchr (
  const void  *s,
  int         c,
  size_t      n
  )
{
  const unsigned char  *p = (const unsigned char *)s;
  unsigned char        ch = (unsigned char)c;

  while (n-- > 0) {
    if (*p == ch) {
      return (void *)p;
    }

    p++;
  }

  return NULL;
}

size_t
strlen (
  const char  *s
  )
{
  const char  *p = s;

  if (s == NULL) {
    return 0;
  }

  while (*p != '\0') {
    p++;
  }

  return (size_t)(p - s);
}

int
strcmp (
  const char  *s1,
  const char  *s2
  )
{
  while ((*s1 != '\0') && (*s1 == *s2)) {
    s1++;
    s2++;
  }

  return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

int
strcoll (
  const char  *s1,
  const char  *s2
  )
{
  return strcmp (s1, s2);
}

int
strncmp (
  const char  *s1,
  const char  *s2,
  size_t      n
  )
{
  while ((n > 0) && (*s1 != '\0') && (*s1 == *s2)) {
    s1++;
    s2++;
    n--;
  }

  if (n == 0) {
    return 0;
  }

  return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

char *
strcpy (
  char        *dest,
  const char  *src
  )
{
  char  *d = dest;

  while ((*d++ = *src++) != '\0') {
  }

  return dest;
}

char *
strncpy (
  char        *dest,
  const char  *src,
  size_t      n
  )
{
  char  *d = dest;

  while ((n > 0) && (*src != '\0')) {
    *d++ = *src++;
    n--;
  }

  while (n > 0) {
    *d++ = '\0';
    n--;
  }

  return dest;
}

char *
strchr (
  const char  *s,
  int         c
  )
{
  unsigned char  ch = (unsigned char)c;

  for (;; s++) {
    if ((unsigned char)*s == ch) {
      return (char *)s;
    }

    if (*s == '\0') {
      return NULL;
    }
  }
}

char *
strrchr (
  const char  *s,
  int         c
  )
{
  unsigned char  ch   = (unsigned char)c;
  const char     *hit = NULL;

  for (;; s++) {
    if ((unsigned char)*s == ch) {
      hit = s;
    }

    if (*s == '\0') {
      return (char *)hit;
    }
  }
}

size_t
strspn (
  const char  *s,
  const char  *accept
  )
{
  const char  *p = s;

  while ((*p != '\0') && (strchr (accept, (unsigned char)*p) != NULL)) {
    p++;
  }

  return (size_t)(p - s);
}

size_t
strcspn (
  const char  *s,
  const char  *reject
  )
{
  const char  *p = s;

  while ((*p != '\0') && (strchr (reject, (unsigned char)*p) == NULL)) {
    p++;
  }

  return (size_t)(p - s);
}

char *
strpbrk (
  const char  *s,
  const char  *accept
  )
{
  while (*s != '\0') {
    if (strchr (accept, (unsigned char)*s) != NULL) {
      return (char *)s;
    }

    s++;
  }

  return NULL;
}

char *
strstr (
  const char  *haystack,
  const char  *needle
  )
{
  size_t  nlen = strlen (needle);

  if (nlen == 0) {
    return (char *)haystack;
  }

  while (*haystack != '\0') {
    if ((*haystack == *needle) && (strncmp (haystack, needle, nlen) == 0)) {
      return (char *)haystack;
    }

    haystack++;
  }

  return NULL;
}

char *
strerror (
  int  errnum
  )
{
  switch (errnum) {
    case 0:      return "success";
    case EDOM:   return "math domain error";
    case ERANGE: return "math range error";
    case ENOENT: return "no such file or directory";
    case EINVAL: return "invalid argument";
    case ENOMEM: return "out of memory";
    case EACCES: return "permission denied";
    case EIO:    return "I/O error";
    default:     return "unknown error";
  }
}

/* =========================================================================
 * ctype, locale, signal, stdlib basics
 * ========================================================================= */

int isdigit (int c)  { return (c >= '0' && c <= '9'); }
int islower (int c)  { return (c >= 'a' && c <= 'z'); }
int isupper (int c)  { return (c >= 'A' && c <= 'Z'); }
int isalpha (int c)  { return islower (c) || isupper (c); }
int isalnum (int c)  { return isalpha (c) || isdigit (c); }
int isxdigit (int c) { return isdigit (c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isspace (int c)  { return (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'); }
int iscntrl (int c)  { return ((unsigned int)c < 0x20U) || (c == 0x7F); }
int isprint (int c)  { return (c >= 0x20 && c <= 0x7E); }
int isgraph (int c)  { return (c > 0x20 && c <= 0x7E); }
int ispunct (int c)  { return isgraph (c) && !isalnum (c); }
int tolower (int c)  { return isupper (c) ? (c + ('a' - 'A')) : c; }
int toupper (int c)  { return islower (c) ? (c - ('a' - 'A')) : c; }

static struct lconv  gCLocale = { ".", "", "" };

char *
setlocale (
  int         category,
  const char  *locale
  )
{
  (void)category;
  if ((locale == NULL) || (locale[0] == '\0') || (strcmp (locale, "C") == 0)) {
    return "C";
  }

  return NULL;
}

struct lconv *
localeconv (
  void
  )
{
  return &gCLocale;
}

sighandler_t
signal (
  int           signum,
  sighandler_t  handler
  )
{
  (void)signum;
  (void)handler;
  return SIG_DFL;
}

void
abort (
  void
  )
{
  if (gAbortHook != NULL) {
    gAbortHook ();
  }

  CpuDeadLoop ();
}

void
exit (
  int  status
  )
{
  (void)status;
  abort ();
}

char *
getenv (
  const char  *name
  )
{
  (void)name;
  return NULL;
}

int
system (
  const char  *command
  )
{
  (void)command;
  return -1;
}

int abs (int j)             { return (j < 0) ? -j : j; }
long labs (long j)          { return (j < 0) ? -j : j; }
long long llabs (long long j) { return (j < 0) ? -j : j; }

static uint64_t  gRandState = 1;

void
srand (
  unsigned int  seed
  )
{
  gRandState = (uint64_t)seed;
}

int
rand (
  void
  )
{
  gRandState = gRandState * 6364136223846793005ULL + 1442695040888963407ULL;
  return (int)((gRandState >> 32) & RAND_MAX);
}

/* =========================================================================
 * time.h (backed by EFI_RUNTIME_SERVICES->GetTime)
 * ========================================================================= */

static int
IsLeapYear (
  int  y
  )
{
  return ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
}

static int64_t
DaysFromCivil (
  int  y,
  int  m,
  int  d
  )
{
  int      yy  = y - (m <= 2);
  int      era = (yy >= 0 ? yy : yy - 399) / 400;
  int      yoe = yy - era * 400;
  int      doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int      doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

  return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

time_t
time (
  time_t  *timer
  )
{
  EFI_TIME  t;
  time_t    res = 0;

  if ((gRT != NULL) && (gRT->GetTime != NULL) && !EFI_ERROR (gRT->GetTime (&t, NULL))) {
    int64_t  days = DaysFromCivil ((int)t.Year, (int)t.Month, (int)t.Day);
    res = (time_t)(days * 86400LL + (int64_t)t.Hour * 3600LL + (int64_t)t.Minute * 60LL + (int64_t)t.Second);
  }

  if (timer != NULL) {
    *timer = res;
  }

  return res;
}

clock_t
clock (
  void
  )
{
  static time_t  base = 0;
  EFI_TIME       t;

  if ((gRT != NULL) && (gRT->GetTime != NULL) && !EFI_ERROR (gRT->GetTime (&t, NULL))) {
    time_t  sec = (time_t)(DaysFromCivil ((int)t.Year, (int)t.Month, (int)t.Day) * 86400LL +
                           (int64_t)t.Hour * 3600LL + (int64_t)t.Minute * 60LL + (int64_t)t.Second);
    if (base == 0) {
      base = sec;
    }

    return (clock_t)((sec - base) * 1000LL + (int64_t)(t.Nanosecond / 1000000U));
  }

  return 0;
}

double
difftime (
  time_t  end,
  time_t  beginning
  )
{
  return (double)(end - beginning);
}

time_t
mktime (
  struct tm  *tp
  )
{
  if (tp == NULL) {
    return (time_t)-1;
  }

  return (time_t)(DaysFromCivil (tp->tm_year + 1900, tp->tm_mon + 1, tp->tm_mday) * 86400LL +
                  (int64_t)tp->tm_hour * 3600LL + (int64_t)tp->tm_min * 60LL + (int64_t)tp->tm_sec);
}

static struct tm  gTmBuf;

struct tm *
gmtime (
  const time_t  *timer
  )
{
  static const int  mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
  int64_t           t         = (timer != NULL) ? (int64_t)*timer : 0;
  int64_t           days      = t / 86400LL;
  int64_t           rem       = t % 86400LL;
  int               year      = 1970;
  int               mon       = 0;

  if (rem < 0) {
    rem += 86400LL;
    days--;
  }

  gTmBuf.tm_hour = (int)(rem / 3600LL);
  rem %= 3600LL;
  gTmBuf.tm_min  = (int)(rem / 60LL);
  gTmBuf.tm_sec  = (int)(rem % 60LL);
  gTmBuf.tm_wday = (int)((days + 4) % 7);
  if (gTmBuf.tm_wday < 0) {
    gTmBuf.tm_wday += 7;
  }

  while (days >= (IsLeapYear (year) ? 366 : 365)) {
    days -= (IsLeapYear (year) ? 366 : 365);
    year++;
  }

  while (days < 0) {
    year--;
    days += (IsLeapYear (year) ? 366 : 365);
  }

  gTmBuf.tm_yday = (int)days;
  for (mon = 0; mon < 12; mon++) {
    int  dm = mdays[mon] + ((mon == 1 && IsLeapYear (year)) ? 1 : 0);
    if (days < dm) {
      break;
    }

    days -= dm;
  }

  gTmBuf.tm_year  = year - 1900;
  gTmBuf.tm_mon   = mon;
  gTmBuf.tm_mday  = (int)days + 1;
  gTmBuf.tm_isdst = 0;
  return &gTmBuf;
}

struct tm *
localtime (
  const time_t  *timer
  )
{
  return gmtime (timer);
}

size_t
strftime (
  char             *s,
  size_t           maxsize,
  const char       *format,
  const struct tm  *tp
  )
{
  (void)format;
  if ((s == NULL) || (maxsize == 0) || (tp == NULL)) {
    return 0;
  }

  {
    int  n = snprintf (
               s,
               maxsize,
               "%04d-%02d-%02d %02d:%02d:%02d",
               tp->tm_year + 1900,
               tp->tm_mon + 1,
               tp->tm_mday,
               tp->tm_hour,
               tp->tm_min,
               tp->tm_sec
               );
    return ((n > 0) && ((size_t)n < maxsize)) ? (size_t)n : 0;
  }
}

/* =========================================================================
 * IEEE-754 math helpers (no external libm)
 * ========================================================================= */

typedef union {
  double    d;
  uint64_t  u;
} DBL_BITS;

static const double  kPi   = 3.1415926535897932384626433832795;
static const double  kPi2  = 1.5707963267948966192313216916398;
static const double  kLn2  = 0.69314718055994530941723212145818;
static const double  kLn10 = 2.3025850929940456840179914546844;

double
fabs (
  double  x
  )
{
  DBL_BITS  b;
  b.d  = x;
  b.u &= 0x7FFFFFFFFFFFFFFFULL;
  return b.d;
}

double
floor (
  double  x
  )
{
  if (isnan (x) || isinf (x) || (fabs (x) >= 4503599627370496.0)) {
    return x;
  }

  {
    int64_t  i = (int64_t)x;
    double   r = (double)i;
    if (r > x) {
      r -= 1.0;
    }

    return r;
  }
}

double
ceil (
  double  x
  )
{
  if (isnan (x) || isinf (x) || (fabs (x) >= 4503599627370496.0)) {
    return x;
  }

  {
    int64_t  i = (int64_t)x;
    double   r = (double)i;
    if (r < x) {
      r += 1.0;
    }

    return r;
  }
}

double
modf (
  double  x,
  double  *iptr
  )
{
  double  ip;

  if (isnan (x)) {
    if (iptr != NULL) {
      *iptr = x;
    }

    return x;
  }

  if (isinf (x) || (fabs (x) >= 4503599627370496.0)) {
    if (iptr != NULL) {
      *iptr = x;
    }

    DBL_BITS  z;
    z.d  = x;
    z.u &= 0x8000000000000000ULL;
    return z.d;
  }

  ip = (double)(int64_t)x;
  if (iptr != NULL) {
    *iptr = ip;
  }

  return x - ip;
}

double
fmod (
  double  x,
  double  y
  )
{
  double  q;
  double  r;

  if (isnan (x) || isnan (y) || isinf (x) || (y == 0.0)) {
    errno = EDOM;
    return NAN;
  }

  if (isinf (y)) {
    return x;
  }

  {
    double  ax = fabs (x);
    double  ay = fabs (y);
    if (ax < ay) {
      return x;
    }

    q = floor (ax / ay);
    r = ax - q * ay;
    if (r >= ay) {
      r -= ay;
    } else if (r < 0.0) {
      r += ay;
    }

    return (x < 0.0) ? -r : r;
  }
}

double
frexp (
  double  x,
  int     *exp_out
  )
{
  DBL_BITS  b;
  int       e;

  if (x == 0.0 || isnan (x) || isinf (x)) {
    if (exp_out != NULL) {
      *exp_out = 0;
    }

    return x;
  }

  b.d = x;
  e   = (int)((b.u >> 52) & 0x7FFULL);
  if (e == 0) {
    /* Subnormal */
    b.d *= 18014398509481984.0; /* 2^54 */
    e    = (int)((b.u >> 52) & 0x7FFULL) - 54;
  }

  if (exp_out != NULL) {
    *exp_out = e - 1022;
  }

  b.u = (b.u & 0x800FFFFFFFFFFFFFULL) | 0x3FE0000000000000ULL;
  return b.d;
}

double
ldexp (
  double  x,
  int     exp_in
  )
{
  DBL_BITS  s;
  int       step;

  if (x == 0.0 || isnan (x) || isinf (x) || exp_in == 0) {
    return x;
  }

  while (exp_in > 0) {
    step    = (exp_in > 1023) ? 1023 : exp_in;
    s.u     = (uint64_t)(step + 1023) << 52;
    x      *= s.d;
    exp_in -= step;
    if (isinf (x)) {
      return x;
    }
  }

  while (exp_in < 0) {
    step    = (exp_in < -1022) ? -1022 : exp_in;
    s.u     = (uint64_t)(step + 1023) << 52;
    x      *= s.d;
    exp_in -= step;
    if (x == 0.0) {
      return x;
    }
  }

  return x;
}

double
sqrt (
  double  x
  )
{
  if (isnan (x) || (x == 0.0)) {
    return x;
  }

  if (x < 0.0) {
    errno = EDOM;
    return NAN;
  }

  if (isinf (x)) {
    return x;
  }

  /* SSE2 sqrtsd instruction directly via inline asm */
  {
    double  res;
    __asm__ __volatile__ ("sqrtsd %1, %0" : "=x" (res) : "x" (x));
    return res;
  }
}

double
exp (
  double  x
  )
{
  int     k;
  double  r;
  double  term;
  double  sum;
  int     i;

  if (isnan (x)) {
    return x;
  }

  if (x > 709.782712893384) {
    errno = ERANGE;
    return INFINITY;
  }

  if (x < -745.1332191019412) {
    return 0.0;
  }

  k    = (int)floor (x / kLn2 + 0.5);
  r    = x - (double)k * kLn2;
  term = 1.0;
  sum  = 1.0;
  for (i = 1; i <= 24; i++) {
    term *= r / (double)i;
    sum  += term;
    if (fabs (term) < 1e-17 * fabs (sum)) {
      break;
    }
  }

  return ldexp (sum, k);
}

double
log (
  double  x
  )
{
  int     k;
  double  m;
  double  t;
  double  t2;
  double  pow_t;
  double  sum;
  int     i;

  if (isnan (x)) {
    return x;
  }

  if (x < 0.0) {
    errno = EDOM;
    return NAN;
  }

  if (x == 0.0) {
    errno = ERANGE;
    return -INFINITY;
  }

  if (isinf (x)) {
    return x;
  }

  m = frexp (x, &k);
  /* Normalize m into [sqrt(0.5), sqrt(2)] for rapid convergence */
  if (m < 0.70710678118654752) {
    m *= 2.0;
    k--;
  }

  t     = (m - 1.0) / (m + 1.0);
  t2    = t * t;
  pow_t = t;
  sum   = 0.0;
  for (i = 1; i <= 45; i += 2) {
    double  add = pow_t / (double)i;
    sum   += add;
    pow_t *= t2;
    if (fabs (add) < 1e-17) {
      break;
    }
  }

  return 2.0 * sum + (double)k * kLn2;
}

double
log2 (
  double  x
  )
{
  return log (x) / kLn2;
}

double
log10 (
  double  x
  )
{
  return log (x) / kLn10;
}

double
pow (
  double  x,
  double  y
  )
{
  int64_t  iy;
  int      is_int;
  int      is_odd;

  if (y == 0.0) {
    return 1.0;
  }

  if (x == 1.0) {
    return 1.0;
  }

  if (isnan (x) || isnan (y)) {
    return NAN;
  }

  if (x == 0.0) {
    if (y > 0.0) {
      return 0.0;
    }

    errno = ERANGE;
    return INFINITY;
  }

  is_int = (fabs (y) < 9007199254740992.0) && (floor (y) == y);
  if (is_int && (fabs (y) <= 1.0e9)) {
    int64_t  n    = (int64_t)y;
    int      neg  = (n < 0);
    uint64_t expu = neg ? (uint64_t)(-n) : (uint64_t)n;
    double   base = x;
    double   acc  = 1.0;

    while (expu > 0) {
      if ((expu & 1ULL) != 0) {
        acc *= base;
      }

      expu >>= 1;
      if (expu > 0) {
        base *= base;
      }
    }

    return neg ? (1.0 / acc) : acc;
  }

  if (x < 0.0) {
    if (!is_int) {
      errno = EDOM;
      return NAN;
    }

    iy     = (int64_t)y;
    is_odd = ((iy & 1LL) != 0);
    return is_odd ? -exp (y * log (-x)) : exp (y * log (-x));
  }

  return exp (y * log (x));
}

static double
ReduceAngle (
  double  x
  )
{
  double  twoPi = 2.0 * kPi;
  if (fabs (x) > twoPi) {
    x = fmod (x, twoPi);
  }

  if (x > kPi) {
    x -= twoPi;
  } else if (x < -kPi) {
    x += twoPi;
  }

  return x;
}

double
sin (
  double  x
  )
{
  double  x2;
  double  term;
  double  sum;
  int     i;

  if (isnan (x) || isinf (x)) {
    return NAN;
  }

  x = ReduceAngle (x);
  if (x > kPi2) {
    x = kPi - x;
  } else if (x < -kPi2) {
    x = -kPi - x;
  }

  x2   = x * x;
  term = x;
  sum  = x;
  for (i = 1; i <= 16; i++) {
    term *= -x2 / (double)((2 * i) * (2 * i + 1));
    sum  += term;
    if (fabs (term) < 1e-17) {
      break;
    }
  }

  return sum;
}

double
cos (
  double  x
  )
{
  double  x2;
  double  term;
  double  sum;
  int     i;
  double  sign = 1.0;

  if (isnan (x) || isinf (x)) {
    return NAN;
  }

  x = ReduceAngle (x);
  if (x > kPi2) {
    x    = kPi - x;
    sign = -1.0;
  } else if (x < -kPi2) {
    x    = -kPi - x;
    sign = -1.0;
  }

  x2   = x * x;
  term = 1.0;
  sum  = 1.0;
  for (i = 1; i <= 16; i++) {
    term *= -x2 / (double)((2 * i - 1) * (2 * i));
    sum  += term;
    if (fabs (term) < 1e-17) {
      break;
    }
  }

  return sign * sum;
}

double
tan (
  double  x
  )
{
  double  c = cos (x);
  if (c == 0.0) {
    return (sin (x) >= 0.0) ? INFINITY : -INFINITY;
  }

  return sin (x) / c;
}

double
atan (
  double  x
  )
{
  int     neg  = 0;
  int     inv  = 0;
  int     half = 0;
  double  x2;
  double  term;
  double  sum;
  double  res;
  int     i;

  if (isnan (x)) {
    return x;
  }

  if (x < 0.0) {
    neg = 1;
    x   = -x;
  }

  if (isinf (x)) {
    return neg ? -kPi2 : kPi2;
  }

  if (x > 1.0) {
    inv = 1;
    x   = 1.0 / x;
  }

  if (x > 0.2679491924311227) {
    /* atan(x) = pi/6 + atan((x*sqrt(3)-1)/(x+sqrt(3))) */
    const double  s3 = 1.7320508075688772935;
    half = 1;
    x    = (x * s3 - 1.0) / (x + s3);
  }

  x2   = x * x;
  term = x;
  sum  = x;
  for (i = 1; i <= 20; i++) {
    term *= -x2;
    sum  += term / (double)(2 * i + 1);
    if (fabs (term) < 1e-17) {
      break;
    }
  }

  res = sum;
  if (half) {
    res += kPi / 6.0;
  }

  if (inv) {
    res = kPi2 - res;
  }

  return neg ? -res : res;
}

double
atan2 (
  double  y,
  double  x
  )
{
  if (isnan (x) || isnan (y)) {
    return NAN;
  }

  if (x > 0.0) {
    return atan (y / x);
  }

  if (x < 0.0) {
    return (y >= 0.0) ? (atan (y / x) + kPi) : (atan (y / x) - kPi);
  }

  if (y > 0.0) {
    return kPi2;
  }

  if (y < 0.0) {
    return -kPi2;
  }

  return 0.0;
}

double
asin (
  double  x
  )
{
  if (isnan (x) || fabs (x) > 1.0) {
    errno = EDOM;
    return NAN;
  }

  if (x == 1.0) {
    return kPi2;
  }

  if (x == -1.0) {
    return -kPi2;
  }

  return atan (x / sqrt (1.0 - x * x));
}

double
acos (
  double  x
  )
{
  if (isnan (x) || fabs (x) > 1.0) {
    errno = EDOM;
    return NAN;
  }

  return kPi2 - asin (x);
}

/* =========================================================================
 * Number parsing (strtol / strtoul / strtoll / strtoull / strtod / strtof)
 * ========================================================================= */

static int
DigitVal (
  unsigned char  c
  )
{
  if (c >= '0' && c <= '9') {
    return (int)(c - '0');
  }

  if (c >= 'a' && c <= 'z') {
    return (int)(c - 'a') + 10;
  }

  if (c >= 'A' && c <= 'Z') {
    return (int)(c - 'A') + 10;
  }

  return 100;
}

unsigned long long
strtoull (
  const char  *nptr,
  char        **endptr,
  int         base
  )
{
  const char          *s      = nptr;
  unsigned long long  acc     = 0;
  int                 neg     = 0;
  int                 any     = 0;
  int                 ovf     = 0;
  unsigned long long  cutoff;
  unsigned int        cutlim;

  while (isspace ((unsigned char)*s)) {
    s++;
  }

  if (*s == '-') {
    neg = 1;
    s++;
  } else if (*s == '+') {
    s++;
  }

  if ((base == 0 || base == 16) && (s[0] == '0') && (s[1] == 'x' || s[1] == 'X')) {
    s   += 2;
    base = 16;
  } else if (base == 0) {
    base = (*s == '0') ? 8 : 10;
  }

  if ((base < 2) || (base > 36)) {
    if (endptr != NULL) {
      *endptr = (char *)nptr;
    }

    errno = EINVAL;
    return 0;
  }

  cutoff = ULLONG_MAX / (unsigned long long)base;
  cutlim = (unsigned int)(ULLONG_MAX % (unsigned long long)base);

  for (;; s++) {
    int  d = DigitVal ((unsigned char)*s);
    if (d >= base) {
      break;
    }

    any = 1;
    if (ovf || (acc > cutoff) || (acc == cutoff && (unsigned int)d > cutlim)) {
      ovf = 1;
    } else {
      acc = acc * (unsigned long long)base + (unsigned long long)d;
    }
  }

  if (!any) {
    if (endptr != NULL) {
      *endptr = (char *)nptr;
    }

    return 0;
  }

  if (endptr != NULL) {
    *endptr = (char *)s;
  }

  if (ovf) {
    errno = ERANGE;
    return ULLONG_MAX;
  }

  return neg ? (0ULL - acc) : acc;
}

long long
strtoll (
  const char  *nptr,
  char        **endptr,
  int         base
  )
{
  const char          *s   = nptr;
  int                 neg  = 0;
  unsigned long long  uval;
  char                *end = NULL;

  while (isspace ((unsigned char)*s)) {
    s++;
  }

  if (*s == '-') {
    neg = 1;
  }

  uval = strtoull (nptr, &end, base);
  if (endptr != NULL) {
    *endptr = end;
  }

  if (end == nptr) {
    return 0;
  }

  if (neg) {
    if (uval != 0 && (0ULL - uval) > (unsigned long long)LLONG_MAX + 1ULL) {
      errno = ERANGE;
      return LLONG_MIN;
    }

    return (long long)uval;
  }

  if (uval > (unsigned long long)LLONG_MAX) {
    errno = ERANGE;
    return LLONG_MAX;
  }

  return (long long)uval;
}

unsigned long
strtoul (
  const char  *nptr,
  char        **endptr,
  int         base
  )
{
  unsigned long long  v = strtoull (nptr, endptr, base);
  if (v > (unsigned long long)ULONG_MAX) {
    errno = ERANGE;
    return ULONG_MAX;
  }

  return (unsigned long)v;
}

long
strtol (
  const char  *nptr,
  char        **endptr,
  int         base
  )
{
  long long  v = strtoll (nptr, endptr, base);
  if (v > (long long)LONG_MAX) {
    errno = ERANGE;
    return LONG_MAX;
  }

  if (v < (long long)LONG_MIN) {
    errno = ERANGE;
    return LONG_MIN;
  }

  return (long)v;
}

double
strtod (
  const char  *nptr,
  char        **endptr
  )
{
  const char  *s   = nptr;
  int         neg  = 0;
  int         any  = 0;
  double      val  = 0.0;

  while (isspace ((unsigned char)*s)) {
    s++;
  }

  if (*s == '-') {
    neg = 1;
    s++;
  } else if (*s == '+') {
    s++;
  }

  /* inf / infinity / nan */
  if (tolower ((unsigned char)s[0]) == 'i' &&
      tolower ((unsigned char)s[1]) == 'n' &&
      tolower ((unsigned char)s[2]) == 'f')
  {
    s += 3;
    if (tolower ((unsigned char)s[0]) == 'i' &&
        tolower ((unsigned char)s[1]) == 'n' &&
        tolower ((unsigned char)s[2]) == 'i' &&
        tolower ((unsigned char)s[3]) == 't' &&
        tolower ((unsigned char)s[4]) == 'y')
    {
      s += 5;
    }

    if (endptr != NULL) {
      *endptr = (char *)s;
    }

    return neg ? -INFINITY : INFINITY;
  }

  if (tolower ((unsigned char)s[0]) == 'n' &&
      tolower ((unsigned char)s[1]) == 'a' &&
      tolower ((unsigned char)s[2]) == 'n')
  {
    s += 3;
    if (endptr != NULL) {
      *endptr = (char *)s;
    }

    return neg ? -NAN : NAN;
  }

  /* Hex floating-point: 0x1.8p+1 */
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    const char  *hs    = s + 2;
    double      frac   = 0.0;
    double      scale  = 1.0 / 16.0;
    int         exp2   = 0;
    int         eneg   = 0;
    int         hdigits = 0;

    while (isxdigit ((unsigned char)*hs)) {
      val = val * 16.0 + (double)DigitVal ((unsigned char)*hs++);
      hdigits++;
    }

    if (*hs == '.') {
      hs++;
      while (isxdigit ((unsigned char)*hs)) {
        frac  += (double)DigitVal ((unsigned char)*hs++) * scale;
        scale /= 16.0;
        hdigits++;
      }

      val += frac;
    }

    if (hdigits > 0) {
      if (*hs == 'p' || *hs == 'P') {
        const char  *ep = hs + 1;
        if (*ep == '-') {
          eneg = 1;
          ep++;
        } else if (*ep == '+') {
          ep++;
        }

        if (isdigit ((unsigned char)*ep)) {
          while (isdigit ((unsigned char)*ep)) {
            if (exp2 < 100000) {
              exp2 = exp2 * 10 + (*ep - '0');
            }

            ep++;
          }

          hs = ep;
        }
      }

      if (endptr != NULL) {
        *endptr = (char *)hs;
      }

      val = ldexp (val, eneg ? -exp2 : exp2);
      return neg ? -val : val;
    }
  }

  /* Decimal floating-point */
  while (isdigit ((unsigned char)*s)) {
    val = val * 10.0 + (double)(*s - '0');
    s++;
    any = 1;
  }

  if (*s == '.') {
    double  frac_div = 1.0;
    s++;
    while (isdigit ((unsigned char)*s)) {
      frac_div *= 10.0;
      val      += (double)(*s - '0') / frac_div;
      s++;
      any = 1;
    }
  }

  if (!any) {
    if (endptr != NULL) {
      *endptr = (char *)nptr;
    }

    return 0.0;
  }

  if (*s == 'e' || *s == 'E') {
    const char  *ep   = s + 1;
    int         eneg  = 0;
    int         exp10 = 0;

    if (*ep == '-') {
      eneg = 1;
      ep++;
    } else if (*ep == '+') {
      ep++;
    }

    if (isdigit ((unsigned char)*ep)) {
      while (isdigit ((unsigned char)*ep)) {
        if (exp10 < 10000) {
          exp10 = exp10 * 10 + (*ep - '0');
        }

        ep++;
      }

      s = ep;
      if (eneg) {
        val *= pow (10.0, -(double)exp10);
      } else {
        val *= pow (10.0, (double)exp10);
      }
    }
  }

  if (endptr != NULL) {
    *endptr = (char *)s;
  }

  return neg ? -val : val;
}

float
strtof (
  const char  *nptr,
  char        **endptr
  )
{
  return (float)strtod (nptr, endptr);
}

/* =========================================================================
 * Formatted output (vsnprintf / snprintf / sprintf / stdio stubs)
 * ========================================================================= */

typedef struct {
  char    *Buf;
  size_t  Cap;
  size_t  Len;
} FMT_OUT;

static void
FmtPutChar (
  FMT_OUT  *o,
  char     c
  )
{
  if ((o->Buf != NULL) && (o->Cap > 0) && (o->Len + 1 < o->Cap)) {
    o->Buf[o->Len] = c;
  }

  o->Len++;
}

static void
FmtPutStr (
  FMT_OUT     *o,
  const char  *s,
  size_t      n
  )
{
  size_t  i;
  for (i = 0; i < n; i++) {
    FmtPutChar (o, s[i]);
  }
}

static void
FmtPad (
  FMT_OUT  *o,
  char     c,
  int      n
  )
{
  while (n-- > 0) {
    FmtPutChar (o, c);
  }
}

static void
FmtWriteInt (
  FMT_OUT             *o,
  unsigned long long  val,
  int                 neg,
  unsigned int        base,
  int                 upper,
  int                 flags,
  int                 width,
  int                 prec,
  int                 isSigned
  )
{
  /* flags: 1=left(-), 2=plus(+), 4=space( ), 8=alt(#), 16=zero(0) */
  static const char  digLo[] = "0123456789abcdef";
  static const char  digUp[] = "0123456789ABCDEF";
  const char         *dig    = upper ? digUp : digLo;
  char               tmp[32];
  int                tlen    = 0;
  char               prefix[3];
  int                plen    = 0;
  int                zpad    = 0;
  int                total;

  if (val == 0 && prec == 0) {
    tlen = 0;
  } else {
    unsigned long long  v = val;
    do {
      tmp[tlen++] = dig[v % base];
      v          /= base;
    } while (v != 0 && tlen < (int)sizeof (tmp));
  }

  if (neg) {
    prefix[plen++] = '-';
  } else if (isSigned && (flags & 2)) {
    prefix[plen++] = '+';
  } else if (isSigned && (flags & 4)) {
    prefix[plen++] = ' ';
  }

  if ((flags & 8) && (val != 0 || (base == 8 && prec == 0))) {
    if (base == 16) {
      prefix[plen++] = '0';
      prefix[plen++] = upper ? 'X' : 'x';
    } else if (base == 8 && (tlen == 0 || tmp[tlen - 1] != '0')) {
      prefix[plen++] = '0';
    }
  }

  if (prec > tlen) {
    zpad = prec - tlen;
  }

  total = plen + zpad + tlen;
  if (!(flags & 1) && !((flags & 16) && prec < 0)) {
    FmtPad (o, ' ', width - total);
  }

  FmtPutStr (o, prefix, (size_t)plen);
  if (!(flags & 1) && (flags & 16) && prec < 0) {
    FmtPad (o, '0', width - total);
  }

  FmtPad (o, '0', zpad);
  while (tlen > 0) {
    FmtPutChar (o, tmp[--tlen]);
  }

  if (flags & 1) {
    FmtPad (o, ' ', width - total);
  }
}

static void
FmtWriteFloat (
  FMT_OUT  *o,
  double   val,
  char     spec,
  int      flags,
  int      width,
  int      prec
  )
{
  /* flags: 1=left(-), 2=plus(+), 4=space( ), 8=alt(#), 16=zero(0) */
  int       upper = (spec == 'F' || spec == 'E' || spec == 'G' || spec == 'A');
  char      lspec = (char)tolower ((unsigned char)spec);
  DBL_BITS  db;
  int       neg;
  char      signCh = 0;
  char      body[160];
  int       blen   = 0;

  db.d = val;
  neg  = (int)((db.u >> 63) & 1ULL);
  if (neg && !isnan (val)) {
    signCh = '-';
  } else if (flags & 2) {
    signCh = '+';
  } else if (flags & 4) {
    signCh = ' ';
  }

  if (isnan (val)) {
    const char  *s = upper ? "NAN" : "nan";
    int         i;
    for (i = 0; i < 3; i++) {
      body[blen++] = s[i];
    }

    flags &= ~16;
  } else if (isinf (val)) {
    const char  *s = upper ? "INF" : "inf";
    int         i;
    for (i = 0; i < 3; i++) {
      body[blen++] = s[i];
    }

    flags &= ~16;
  } else if (lspec == 'a') {
    /* Hexadecimal float %a/%A for Lua string.format("%a") */
    static const char  digLo[] = "0123456789abcdef";
    static const char  digUp[] = "0123456789ABCDEF";
    const char         *dig    = upper ? digUp : digLo;
    uint64_t           expBits = (db.u >> 52) & 0x7FFULL;
    uint64_t           mant    = db.u & 0x000FFFFFFFFFFFFFULL;
    int                exp2    = 0;
    int                lead    = 0;
    char               frac[16];
    int                flen    = 0;
    int                i;

    if (expBits == 0 && mant == 0) {
      lead = 0;
      exp2 = 0;
    } else if (expBits == 0) {
      lead = 0;
      exp2 = -1022;
    } else {
      lead = 1;
      exp2 = (int)expBits - 1023;
    }

    for (i = 0; i < 13; i++) {
      frac[flen++] = dig[(mant >> ((12 - i) * 4)) & 0xFULL];
    }

    if (prec >= 0) {
      if (prec < flen) {
        flen = prec;
      }
    } else {
      while (flen > 0 && frac[flen - 1] == '0') {
        flen--;
      }
    }

    body[blen++] = '0';
    body[blen++] = upper ? 'X' : 'x';
    body[blen++] = (char)('0' + lead);
    if (flen > 0 || (flags & 8)) {
      body[blen++] = '.';
      for (i = 0; i < flen; i++) {
        body[blen++] = frac[i];
      }

      for (i = flen; i < prec; i++) {
        body[blen++] = '0';
      }
    }

    body[blen++] = upper ? 'P' : 'p';
    body[blen++] = (exp2 < 0) ? '-' : '+';
    {
      int   ae   = (exp2 < 0) ? -exp2 : exp2;
      char  et[8];
      int   etn  = 0;
      do {
        et[etn++] = (char)('0' + (ae % 10));
        ae       /= 10;
      } while (ae > 0);
      while (etn > 0) {
        body[blen++] = et[--etn];
      }
    }
  } else {
    double  av        = fabs (val);
    int     useExp    = 0;
    int     stripZero = 0;
    int     p         = (prec < 0) ? 6 : prec;
    int     exp10     = 0;
    double  scaled    = av;

    if (p > 40) {
      p = 40;
    }

    if (lspec == 'g') {
      int  sig = (p == 0) ? 1 : p;
      stripZero = !(flags & 8);
      if (av != 0.0) {
        double  tmp = av;
        while (tmp >= 10.0 && exp10 < 400) {
          tmp /= 10.0;
          exp10++;
        }

        while (tmp < 1.0 && exp10 > -400) {
          tmp *= 10.0;
          exp10--;
        }
      }

      if (exp10 < -4 || exp10 >= sig) {
        useExp = 1;
        p      = sig - 1;
      } else {
        useExp = 0;
        p      = sig - 1 - exp10;
        if (p < 0) {
          p = 0;
        }
      }
    } else if (lspec == 'e') {
      useExp = 1;
      if (av != 0.0) {
        double  tmp = av;
        while (tmp >= 10.0 && exp10 < 400) {
          tmp /= 10.0;
          exp10++;
        }

        while (tmp < 1.0 && exp10 > -400) {
          tmp *= 10.0;
          exp10--;
        }
      }
    } else {
      useExp = 0;
    }

    if (useExp) {
      if (exp10 != 0) {
        scaled = av * pow (10.0, -(double)exp10);
        if (scaled >= 10.0) {
          scaled /= 10.0;
          exp10++;
        } else if (scaled > 0.0 && scaled < 1.0) {
          scaled *= 10.0;
          exp10--;
        }
      }
    }

    /* Round scaled to p fractional digits */
    {
      double    half_ulps = 0.5;
      int       i;
      double    intPart;
      double    fracPart;
      char      intBuf[80];
      int       ilen = 0;
      char      fracBuf[48];
      int       flen = 0;

      for (i = 0; i < p; i++) {
        half_ulps /= 10.0;
      }

      if (!useExp && scaled > 1e18) {
        /* Large fixed float: emit integer digits cleanly via scaling */
        double  tmp = scaled;
        int     cnt = 0;
        while (tmp >= 10.0 && cnt < 75) {
          tmp /= 10.0;
          cnt++;
        }

        for (i = 0; i <= cnt && blen < (int)sizeof (body) - 16; i++) {
          int  d = (int)floor (tmp);
          if (d < 0) d = 0;
          if (d > 9) d = 9;
          body[blen++] = (char)('0' + d);
          tmp          = (tmp - (double)d) * 10.0;
        }

        if (p > 0 && !stripZero) {
          body[blen++] = '.';
          for (i = 0; i < p && blen < (int)sizeof (body) - 2; i++) {
            body[blen++] = '0';
          }
        }
      } else {
        scaled += half_ulps;
        if (useExp && scaled >= 10.0) {
          scaled /= 10.0;
          exp10++;
        }

        fracPart = modf (scaled, &intPart);
        {
          uint64_t  iv = (uint64_t)intPart;
          do {
            intBuf[ilen++] = (char)('0' + (iv % 10ULL));
            iv            /= 10ULL;
          } while (iv != 0 && ilen < (int)sizeof (intBuf));
        }

        while (ilen > 0 && blen < (int)sizeof (body) - 8) {
          body[blen++] = intBuf[--ilen];
        }

        for (i = 0; i < p && i < (int)sizeof (fracBuf); i++) {
          int  d;
          fracPart *= 10.0;
          d         = (int)floor (fracPart);
          if (d < 0) d = 0;
          if (d > 9) d = 9;
          fracBuf[flen++] = (char)('0' + d);
          fracPart       -= (double)d;
        }

        if (stripZero) {
          while (flen > 0 && fracBuf[flen - 1] == '0') {
            flen--;
          }
        }

        if (flen > 0 || (flags & 8)) {
          body[blen++] = '.';
          for (i = 0; i < flen && blen < (int)sizeof (body) - 8; i++) {
            body[blen++] = fracBuf[i];
          }
        }

        if (useExp) {
          int   ae  = (exp10 < 0) ? -exp10 : exp10;
          char  eb[8];
          int   ebn = 0;
          body[blen++] = upper ? 'E' : 'e';
          body[blen++] = (exp10 < 0) ? '-' : '+';
          do {
            eb[ebn++] = (char)('0' + (ae % 10));
            ae       /= 10;
          } while (ae > 0);
          if (ebn < 2) {
            body[blen++] = '0';
          }

          while (ebn > 0 && blen < (int)sizeof (body)) {
            body[blen++] = eb[--ebn];
          }
        }
      }
    }
  }

  {
    int  total = (signCh != 0 ? 1 : 0) + blen;
    if (!(flags & 1) && !(flags & 16)) {
      FmtPad (o, ' ', width - total);
    }

    if (signCh != 0) {
      FmtPutChar (o, signCh);
    }

    if (!(flags & 1) && (flags & 16)) {
      FmtPad (o, '0', width - total);
    }

    FmtPutStr (o, body, (size_t)blen);
    if (flags & 1) {
      FmtPad (o, ' ', width - total);
    }
  }
}

int
vsnprintf (
  char        *str,
  size_t      size,
  const char  *format,
  va_list     ap
  )
{
  FMT_OUT     o = { str, size, 0 };
  const char  *p = format;

  while (p != NULL && *p != '\0') {
    int   flags  = 0;
    int   width  = 0;
    int   prec   = -1;
    int   length = 0; /* 0=default, -2=hh, -1=h, 1=l, 2=ll, 3=z/t */
    char  spec;

    if (*p != '%') {
      FmtPutChar (&o, *p++);
      continue;
    }

    p++;
    if (*p == '%') {
      FmtPutChar (&o, '%');
      p++;
      continue;
    }

    /* Flags */
    for (;;) {
      if (*p == '-')      flags |= 1;
      else if (*p == '+') flags |= 2;
      else if (*p == ' ') flags |= 4;
      else if (*p == '#') flags |= 8;
      else if (*p == '0') flags |= 16;
      else break;
      p++;
    }

    /* Width */
    if (*p == '*') {
      width = va_arg (ap, int);
      if (width < 0) {
        flags |= 1;
        width  = -width;
      }

      p++;
    } else {
      while (isdigit ((unsigned char)*p)) {
        width = width * 10 + (*p - '0');
        p++;
      }
    }

    /* Precision */
    if (*p == '.') {
      p++;
      prec = 0;
      if (*p == '*') {
        prec = va_arg (ap, int);
        if (prec < 0) {
          prec = -1;
        }

        p++;
      } else {
        while (isdigit ((unsigned char)*p)) {
          prec = prec * 10 + (*p - '0');
          p++;
        }
      }
    }

    /* Length modifier */
    if (*p == 'h') {
      p++;
      if (*p == 'h') { length = -2; p++; }
      else           { length = -1; }
    } else if (*p == 'l') {
      p++;
      if (*p == 'l') { length = 2; p++; }
      else           { length = 1; }
    } else if (*p == 'z' || *p == 't' || *p == 'j') {
      length = 3;
      p++;
    }

    spec = *p;
    if (spec == '\0') {
      break;
    }

    p++;
    switch (spec) {
      case 'd':
      case 'i': {
        long long           sv;
        unsigned long long  uv;
        int                 neg = 0;

        if (length >= 2)      sv = va_arg (ap, long long);
        else if (length == 1) sv = (long long)va_arg (ap, long);
        else if (length == -1) sv = (long long)(short)va_arg (ap, int);
        else if (length == -2) sv = (long long)(signed char)va_arg (ap, int);
        else                  sv = (long long)va_arg (ap, int);

        if (sv < 0) {
          neg = 1;
          uv  = (unsigned long long)(-(sv + 1)) + 1ULL;
        } else {
          uv = (unsigned long long)sv;
        }

        FmtWriteInt (&o, uv, neg, 10, 0, flags, width, prec, 1);
        break;
      }

      case 'u':
      case 'o':
      case 'x':
      case 'X': {
        unsigned long long  uv;
        unsigned int        base  = (spec == 'o') ? 8U : ((spec == 'u') ? 10U : 16U);
        int                 upper = (spec == 'X');

        if (length >= 2)       uv = va_arg (ap, unsigned long long);
        else if (length == 1)  uv = (unsigned long long)va_arg (ap, unsigned long);
        else if (length == -1) uv = (unsigned long long)(unsigned short)va_arg (ap, unsigned int);
        else if (length == -2) uv = (unsigned long long)(unsigned char)va_arg (ap, unsigned int);
        else                   uv = (unsigned long long)va_arg (ap, unsigned int);

        FmtWriteInt (&o, uv, 0, base, upper, flags, width, prec, 0);
        break;
      }

      case 'p': {
        uintptr_t  pv = (uintptr_t)va_arg (ap, void *);
        FmtWriteInt (&o, (unsigned long long)pv, 0, 16, 0, flags | 8, width, (prec < 0) ? 1 : prec, 0);
        break;
      }

      case 'c': {
        char  ch = (char)va_arg (ap, int);
        if (!(flags & 1)) {
          FmtPad (&o, ' ', width - 1);
        }

        FmtPutChar (&o, ch);
        if (flags & 1) {
          FmtPad (&o, ' ', width - 1);
        }

        break;
      }

      case 's': {
        const char  *s   = va_arg (ap, const char *);
        size_t      slen;
        if (s == NULL) {
          s = "(null)";
        }

        slen = strlen (s);
        if (prec >= 0 && (size_t)prec < slen) {
          slen = (size_t)prec;
        }

        if (!(flags & 1)) {
          FmtPad (&o, ' ', width - (int)slen);
        }

        FmtPutStr (&o, s, slen);
        if (flags & 1) {
          FmtPad (&o, ' ', width - (int)slen);
        }

        break;
      }

      case 'f':
      case 'F':
      case 'e':
      case 'E':
      case 'g':
      case 'G':
      case 'a':
      case 'A': {
        double  dv = va_arg (ap, double);
        FmtWriteFloat (&o, dv, spec, flags, width, prec);
        break;
      }

      default:
        FmtPutChar (&o, spec);
        break;
    }
  }

  if ((str != NULL) && (size > 0)) {
    size_t  nul = (o.Len < size) ? o.Len : (size - 1);
    str[nul] = '\0';
  }

  return (int)o.Len;
}

int
snprintf (
  char        *str,
  size_t      size,
  const char  *format,
  ...
  )
{
  va_list  ap;
  int      r;

  va_start (ap, format);
  r = vsnprintf (str, size, format, ap);
  va_end (ap);
  return r;
}

int
sprintf (
  char        *str,
  const char  *format,
  ...
  )
{
  va_list  ap;
  int      r;

  va_start (ap, format);
  r = vsnprintf (str, 4096, format, ap);
  va_end (ap);
  return r;
}

int
fprintf (
  FILE        *stream,
  const char  *format,
  ...
  )
{
  (void)stream;
  (void)format;
  return 0;
}

int
fputs (
  const char  *s,
  FILE        *stream
  )
{
  (void)s;
  (void)stream;
  return 0;
}

size_t
fwrite (
  const void  *ptr,
  size_t      size,
  size_t      nmemb,
  FILE        *stream
  )
{
  (void)ptr;
  (void)stream;
  return size * nmemb;
}

int
fflush (
  FILE  *stream
  )
{
  (void)stream;
  return 0;
}

FILE *
fopen (
  const char  *pathname,
  const char  *mode
  )
{
  (void)pathname;
  (void)mode;
  errno = ENOENT;
  return NULL;
}

FILE *
freopen (
  const char  *pathname,
  const char  *mode,
  FILE        *stream
  )
{
  (void)pathname;
  (void)mode;
  (void)stream;
  errno = ENOENT;
  return NULL;
}

int
fclose (
  FILE  *stream
  )
{
  (void)stream;
  return 0;
}

size_t
fread (
  void    *ptr,
  size_t  size,
  size_t  nmemb,
  FILE    *stream
  )
{
  (void)ptr;
  (void)size;
  (void)nmemb;
  (void)stream;
  return 0;
}

int
getc (
  FILE  *stream
  )
{
  (void)stream;
  return EOF;
}

int
ungetc (
  int   c,
  FILE  *stream
  )
{
  (void)c;
  (void)stream;
  return EOF;
}

int
ferror (
  FILE  *stream
  )
{
  (void)stream;
  return 0;
}

int
feof (
  FILE  *stream
  )
{
  (void)stream;
  return 1;
}

void
clearerr (
  FILE  *stream
  )
{
  (void)stream;
}
