//
//  Copyright (C) 2011-2024  Nick Gasson
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include "util.h"
#include "jit/jit.h"
#include "jit/jit-ffi.h"
#include "rt/model.h"
#include "rt/mspace.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <string.h>
#include <float.h>
#include <limits.h>
#include <math.h>

static void bit_vec_to_string(jit_scalar_t *args, tlab_t *tlab, int log_base,
                              int first_arg)
{
   const uint8_t *vec_ptr = args[first_arg].pointer;
   int64_t vec_len = ffi_array_length(args[first_arg + 2].integer);

   const size_t result_len = (vec_len + log_base - 1) / log_base;
   const int left_pad = (log_base - (vec_len % log_base)) % log_base;
   char *buf = tlab_alloc(tlab, result_len);

   for (int i = 0; i < result_len; i++) {
      unsigned nibble = 0;
      for (int j = 0; j < log_base; j++) {
         if (i > 0 || j >= left_pad) {
            nibble <<= 1;
            nibble |= !!(vec_ptr[i*log_base + j - left_pad]);
         }
      }

      static const char map[16] = "0123456789ABCDEF";
      buf[i] = map[nibble];
   }

   args[0].pointer = buf;
   args[1].integer = 1;
   args[2].integer = result_len;
}

static void to_string_real_format(jit_scalar_t *args, tlab_t *tlab,
                                  int first_arg)
{
   double value = args[first_arg].real;
   const void *fmt_ptr = args[first_arg + 1].pointer;
   size_t fmt_length = ffi_array_length(args[first_arg + 3].integer);

   if (fmt_length > 0
       && (fmt_ptr == NULL || memchr(fmt_ptr, '\0', fmt_length) != NULL))
      jit_msg(NULL, DIAG_FATAL, "invalid format string in TO_STRING");

   char *fmt_cstr LOCAL = null_terminate(fmt_ptr, fmt_length);

   if (fmt_cstr[0] != '%')
      jit_msg(NULL, DIAG_FATAL, "conversion specification must "
              "start with '%%'");

   const char *p = fmt_cstr + 1;

   // Optional C99 fprintf flags (IEEE 1076-2008 5.2.6)
   while (*p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0')
      p++;

   // Optional field width
   int64_t width = 0;
   while (*p >= '0' && *p <= '9') {
      width = width * 10 + (*p++ - '0');
      if (width > 1000000)
         jit_msg(NULL, DIAG_FATAL, "invalid format \"%s\"", fmt_cstr);
   }

   // Optional precision
   if (*p == '.') {
      p++;
      int64_t prec = 0;
      while (*p >= '0' && *p <= '9') {
         prec = prec * 10 + (*p++ - '0');
         if (prec > 1000000)
            jit_msg(NULL, DIAG_FATAL, "invalid format \"%s\"", fmt_cstr);
      }
   }

   // Required single floating-point conversion specifier at end of string
   switch (*p) {
   case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
   case 'a': case 'A':
      if (p[1] != '\0')
         jit_msg(NULL, DIAG_FATAL, "invalid format \"%s\"", fmt_cstr);
      break;
   default:
      if (*p == '\0')
         jit_msg(NULL, DIAG_FATAL, "invalid format \"%s\"", fmt_cstr);
      else
         jit_msg(NULL, DIAG_FATAL, "illegal character '%c' in format \"%s\"",
                 *p, fmt_cstr + 1);
   }

   char buf[64];
   int len = snprintf(buf, sizeof(buf), fmt_cstr, value);
   if (len < 0)
      jit_msg(NULL, DIAG_FATAL, "invalid format \"%s\"", fmt_cstr);
   else if ((size_t)len < sizeof(buf))
      ffi_return_string(buf, args, tlab);
   else {
      char *ext LOCAL = xmalloc((size_t)len + 1);
      int len2 = snprintf(ext, (size_t)len + 1, fmt_cstr, value);
      if (len2 < 0)
         jit_msg(NULL, DIAG_FATAL, "invalid format \"%s\"", fmt_cstr);

      ffi_return_string(ext, args, tlab);
   }
}

DLLEXPORT
void _std_standard_now(jit_scalar_t *args, tlab_t *tlab)
{
   rt_model_t *m = get_model_or_null();
   args[0].integer = m ? model_now(m, NULL) : 0;
}

DLLEXPORT
void _std_to_string_time(jit_scalar_t *args, tlab_t *tlab)
{
   int64_t value = args[0].integer;
   int64_t unit = args[1].integer;

   const char *unit_str = "";
   switch (unit) {
   case 1ll: unit_str = "fs"; break;
   case 1000ll: unit_str = "ps"; break;
   case 1000000ll: unit_str = "ns"; break;
   case 1000000000ll: unit_str = "us"; break;
   case 1000000000000ll: unit_str = "ms"; break;
   case 1000000000000000ll: unit_str = "sec"; break;
   case 60000000000000000ll: unit_str = "min"; break;
   case 3600000000000000000ll: unit_str = "hr"; break;
   default:
      jit_msg(NULL, DIAG_FATAL, "invalid UNIT argument %"PRIi64" in TO_STRING",
              unit);
   }

   static char buf[64];
   if (value % unit == 0)
      checked_sprintf(buf, sizeof(buf), "%"PRIi64" %s",
                      value / unit, unit_str);
   else
      checked_sprintf(buf, sizeof(buf), "%.*g %s", DBL_DIG,
                      (double)value / (double)unit, unit_str);

   ffi_return_string(buf, args, tlab);
}

DLLEXPORT
void _std_to_string_real_digits(jit_scalar_t *args, tlab_t *tlab)
{
   double value = args[0].real;
   int64_t digits = args[1].integer;

   // Cap digits well below INT_MAX to avoid multi-gigabyte allocations and
   // glibc snprintf EOVERFLOW / multi-second scans on huge precisions.
   const int64_t max_digits = 1000000;
   if (digits < 0 || digits > max_digits)
      jit_msg(NULL, DIAG_FATAL, "invalid DIGITS argument %"PRIi64" in TO_STRING",
              digits);

   char buf[32];
   int len;
   if (digits == 0)
      len = snprintf(buf, sizeof(buf), "%.17g", value);
   else
      len = snprintf(buf, sizeof(buf), "%.*f", (int)digits, value);

   if (len < 0)
      jit_msg(NULL, DIAG_FATAL, "TO_STRING result too long for %"PRIi64" digits",
              digits);
   else if ((size_t)len < sizeof(buf))
      ffi_return_string(buf, args, tlab);
   else {
      char *ext LOCAL = xmalloc((size_t)len + 1);
      int len2;
      if (digits == 0)
         len2 = snprintf(ext, (size_t)len + 1, "%.17g", value);
      else
         len2 = snprintf(ext, (size_t)len + 1, "%.*f", (int)digits, value);

      if (len2 < 0)
         jit_msg(NULL, DIAG_FATAL,
                 "TO_STRING result too long for %"PRIi64" digits", digits);

      ffi_return_string(ext, args, tlab);
   }
}

DLLEXPORT
void _std_to_string_real_format(jit_scalar_t *args, tlab_t *tlab)
{
   to_string_real_format(args, tlab, 0);
}

DLLEXPORT
void _std_to_hstring_bit_vec(jit_scalar_t *args, tlab_t *tlab)
{
   bit_vec_to_string(args, tlab, 4, 0);
}

DLLEXPORT
void _std_to_ostring_bit_vec(jit_scalar_t *args, tlab_t *tlab)
{
   bit_vec_to_string(args, tlab, 3, 0);
}

DLLEXPORT
void _std_to_string_real(jit_scalar_t *args, tlab_t *tlab)
{
   const size_t max = 32;
   char *buf = tlab_alloc(tlab, max);
   size_t len = checked_sprintf(buf, max, "%.*g", DBL_DIG, args[1].real);

   if (isfinite(args[1].real) && strpbrk(buf, ".eE") == NULL && len + 2 < max) {
      buf[len++] = '.';
      buf[len++] = '0';
      buf[len] = '\0';
   }

   args[0].pointer = buf;
   args[1].integer = 1;
   args[2].integer = len;
}

DLLEXPORT
void _polyfill_to_string_real_format(jit_scalar_t *args, tlab_t *tlab)
{
   to_string_real_format(args, tlab, 1);
}

DLLEXPORT
void _polyfill_to_hstring_bit_vec(jit_scalar_t *args, tlab_t *tlab)
{
   bit_vec_to_string(args, tlab, 4, 1);
}

DLLEXPORT
void _polyfill_to_ostring_bit_vec(jit_scalar_t *args, tlab_t *tlab)
{
   bit_vec_to_string(args, tlab, 3, 1);
}

DLLEXPORT
void _std_parse_real(jit_scalar_t *args, tlab_t *tlab)
{
   const char *ptr = args[1].pointer;
   const size_t len = ffi_array_length(args[3].integer);

   char *cstr LOCAL = xmalloc(len + 1);
   size_t out = 0;
   for (size_t i = 0; i < len; i++) {
      if (ptr[i] != '_')
         cstr[out++] = ptr[i];
   }
   cstr[out] = '\0';

   args[0].real = strtod(cstr, NULL);
}

void _std_standard_init(void)
{
   // Dummy function to force linking
}
