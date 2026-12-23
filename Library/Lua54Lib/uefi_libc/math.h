#pragma once

#define HUGE_VAL  (__builtin_huge_val ())
#define INFINITY  (__builtin_inf ())
#define NAN       (__builtin_nan (""))

#define isnan(x)     __builtin_isnan ((double)(x))
#define isinf(x)     __builtin_isinf ((double)(x))
#define isfinite(x)  __builtin_isfinite ((double)(x))

double floor (double x);
double ceil (double x);
double fabs (double x);
double fmod (double x, double y);
double sqrt (double x);
double pow (double x, double y);
double exp (double x);
double log (double x);
double log2 (double x);
double log10 (double x);
double sin (double x);
double cos (double x);
double tan (double x);
double asin (double x);
double acos (double x);
double atan (double x);
double atan2 (double y, double x);
double frexp (double x, int *exp_out);
double ldexp (double x, int exp_in);
double modf (double x, double *iptr);
