//
//  Copyright (C) 2023-2026  Nick Gasson
//  Copyright (C) 2026  Christos Gentsos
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
#include "diag.h"
#include "fbuf.h"
#include "hash.h"
#include "vlog/vlog-number.h"
#include "thread.h"

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

typedef enum {
   RADIX_BIN = 2,
   RADIX_OCT = 8,
   RADIX_DEC = 10,
   RADIX_HEX = 16,
} vlog_radix_t;

typedef struct _bignum {
   unsigned width;
   bool     issigned;
   bool     isscratch;
   uint64_t words[];
} bignum_t;

#define BIGNUM_WORDS(w) (((w) + 63) / 64)

__attribute__((always_inline))
static inline int bignum_words(const bignum_t *bn)
{
   return BIGNUM_WORDS(bn->width);
}

__attribute__((always_inline))
static inline uint64_t *bignum_abits(bignum_t *bn)
{
   return bn->words;
}

__attribute__((always_inline))
static inline uint64_t *bignum_bbits(bignum_t *bn)
{
   return bn->words + bignum_words(bn);
}

__attribute__((always_inline))
static inline int bignum_abit(bignum_t *bn, unsigned n)
{
   assert(n < bn->width);
   return (bignum_abits(bn)[n / 64] >> (n % 64)) & 1;
}

__attribute__((always_inline))
static inline int bignum_bbit(bignum_t *bn, unsigned n)
{
   assert(n < bn->width);
   return (bignum_bbits(bn)[n / 64] >> (n % 64)) & 1;
}

static inline void bignum_set_abit(bignum_t *bn, unsigned n, int b)
{
   if (n < bn->width)
      bignum_abits(bn)[n / 64] |= (uint64_t)(b & 1) << (n % 64);
}

static inline void bignum_set_bbit(bignum_t *bn, unsigned n, int b)
{
   if (n < bn->width)
      bignum_bbits(bn)[n / 64] |= (uint64_t)(b & 1) << (n % 64);
}

static inline void bignum_set_nibble(bignum_t *bn, unsigned n, int value)
{
   for (int i = 0; i < 4; i++)
      bignum_set_abit(bn, n + i, value >> i);
}

static uint32_t bignum_hash(const void *p)
{
   const bignum_t *bn = p;

   uint64_t hash = knuth_hash(bn->width) ^ bn->issigned;

   for (int i = 0; i < bignum_words(bn) * 2; i++)
      hash ^= mix_bits_64(bn->words[i]);

   return hash;
}

static bool bignum_cmp(const void *pa, const void *pb)
{
   const bignum_t *a = pa, *b = pb;

   if (a->width != b->width || a->issigned != b->issigned)
      return false;

   for (int i = 0; i < bignum_words(a) * 2; i++) {
      if (a->words[i] != b->words[i])
         return false;
   }

   return true;
}

static __thread void *bignum_cache = NULL;
static __thread size_t bignum_cachesz = 0;

void vlog_number_thread_cleanup(void)
{
   if (bignum_cache != NULL) {
      ASAN_UNPOISON(bignum_cache, bignum_cachesz);
      free(bignum_cache);
      bignum_cache = NULL;
      bignum_cachesz = 0;
   }
}

static void bignum_scratch(int width, bool issigned, int count,
                           bignum_t *out[count])
{
   const int nwords = MAX(1, BIGNUM_WORDS(width));
   const size_t size = sizeof(bignum_t) + nwords * 2 * sizeof(uint64_t);
   const size_t total_size = count * size;

   if (total_size > bignum_cachesz) {
      bignum_cache = xrealloc(bignum_cache, total_size);
      bignum_cachesz = total_size;
   }

   ASAN_POISON(bignum_cache + total_size, bignum_cachesz - total_size);
   ASAN_UNPOISON(bignum_cache, total_size);

   for (int i = 0; i < count; i++) {
      bignum_t *big = out[i] = bignum_cache + i * size;
      big->width     = width;
      big->issigned  = issigned;
      big->isscratch = true;

      for (int j = 0; j < nwords * 2; j++)
         big->words[j] = 0;
   }
}

static void bignum_sext(bignum_t *out, bignum_t *in)
{
   const int sign_abit = bignum_abit(in, in->width - 1);
   const int sign_bbit = bignum_bbit(in, in->width - 1);
   const int first_word = in->width / 64;
   const int first_bit = in->width % 64;

   uint64_t *abits = bignum_abits(out);
   uint64_t *bbits = bignum_bbits(out);

   if (first_bit != 0) {
      const uint64_t mask = ~UINT64_C(0) << first_bit;
      abits[first_word] |= (sign_abit ? mask : 0);
      bbits[first_word] |= (sign_bbit ? mask : 0);
   }

   const int first_full_word = first_word + (first_bit != 0);
   for (int j = first_full_word; j < bignum_words(out); j++) {
      abits[j] = sign_abit ? ~UINT64_C(0) : 0;
      bbits[j] = sign_bbit ? ~UINT64_C(0) : 0;
   }
}

static void bignum_for_binary(number_t in_left, number_t in_right,
                              bignum_t **out_left, bignum_t **out_right)
{
   const int width = MAX(in_left.big->width, in_right.big->width);
   const bool issigned = in_left.big->issigned && in_right.big->issigned;

   bignum_t *big[2];
   bignum_scratch(width, issigned, 2, big);

   const int out_nwords = BIGNUM_WORDS(width);

   const number_t in[2] = { in_left, in_right };

   for (int i = 0; i < 2; i++) {
      const int in_nwords = BIGNUM_WORDS(in[i].big->width);

      for (int j = 0; j < in_nwords; j++) {
         big[i]->words[j] = in[i].big->words[j];
         big[i]->words[j + out_nwords] = in[i].big->words[j + in_nwords];
      }

      for (int j = in_nwords; j < out_nwords; j++) {
         big[i]->words[j] = 0;
         big[i]->words[j + out_nwords] = 0;
      }

      if (in[i].big->issigned && in[i].big->width < width)
         bignum_sext(big[i], in[i].big);
   }

   *out_left = big[0];
   *out_right = big[1];
}

static bool bignum_is_defined(bignum_t *bn)
{
   const int nwords = bignum_words(bn);
   const uint64_t *bbits = bignum_bbits(bn);

   for (int i = 0; i < nwords; i++) {
      if (bbits[i] != 0)
         return false;
   }

   return true;
}

static number_t number_intern(const bignum_t *in)
{
   static mem_pool_t *pool = NULL;
   static ghash_t *hash = NULL;
   static nvc_lock_t lock = 0;

   INIT_ONCE(
      pool = pool_new();
      hash = ghash_new(32, bignum_hash, bignum_cmp);
   );

   assert(in->isscratch);

   SCOPED_LOCK(lock);

   bignum_t *bn = ghash_get(hash, in);
   if (bn == NULL) {
      const int nwords = bignum_words(in) * 2;
      bn = pool_malloc_flex(pool, sizeof(bignum_t), nwords, sizeof(uint64_t));
      bn->width     = in->width;
      bn->issigned  = in->issigned;
      bn->isscratch = false;

      for (int i = 0; i < nwords; i++)
         bn->words[i] = in->words[i];

      ghash_put(hash, bn, bn);
   }

   return (number_t){ .big = bn };
}

#define MAX_NUMBER_WIDTH (1 << 24)

static void vec2_mask(int size, uint64_t *a);

static void vec2_mul_add_small(int size, uint64_t *a, int *nused,
                               uint64_t mul, uint64_t add)
{
   // a = a * mul + add where only the first *nused words of a are not zero

   const int nwords = BIGNUM_WORDS(size);
   unsigned __int128 carry = add;
   int i = 0;
   for (; i < *nused; i++) {
      const unsigned __int128 t = (unsigned __int128)a[i] * mul + carry;
      a[i] = (uint64_t)t;
      carry = t >> 64;
   }

   if (carry != 0 && i < nwords)
      a[i++] = (uint64_t)carry;

   *nused = i;

   if (i == nwords)
      vec2_mask(size, a);
}

number_t number_new(const char *str, const loc_t *loc)
{
   int width = 32;
   bool issigned = false, unsized = false;
   const char *p = str;
   if (*p == '"')
      width = 8 * (strlen(str) - 2);
   else {
      const char *tick = strchr(str, '\'');
      if (tick == str) {
         p++;
         unsized = true;
      }
      else if (tick == NULL)
         unsized = true;
      else {
         int64_t big = 0;
         for (const char *p = str; p < tick; p++) {
            if (*p >= '0' && *p <= '9') {
               if (big <= MAX_NUMBER_WIDTH)
                  big = (big * 10) + (*p - '0');
            }
            else
               assert(*p == '_' || isspace_iso88591(*p));
         }

         if (big == 0) {
            error_at(loc, "the size of a number must be greater than zero");
            width = 1;
         }
         else if (big > MAX_NUMBER_WIDTH) {
            error_at(loc, "the size of a number cannot be greater than %d "
                     "bits", MAX_NUMBER_WIDTH);
            width = 1;
         }
         else
            width = big;

         p = tick + 1;
         issigned = false;
      }

      if (*p == 's' || *p == 'S') {
         issigned = true;
         p++;
      }
   }

   if (unsized && *str != '"') {
      // The width of an unsized number is at least 32 bits and large enough
      // for all the digits (IEEE 1800 5.7.1)
      int bits = 0;
      const char *q = NULL;
      switch (*p) {
      case 'B': case 'b': bits = 1; q = p + 1; break;
      case 'O': case 'o': bits = 3; q = p + 1; break;
      case 'H': case 'h': bits = 4; q = p + 1; break;
      case 'D': case 'd': bits = 0; q = p + 1; break;
      case '0'...'9':     bits = 0; q = p;     break;
      default: break;
      }

      if (q != NULL) {
         while (isspace_iso88591(*q) || *q == '0' || *q == '_')
            q++;   // Leading zeros do not need bits

         int64_t ndigits = 0;
         for (; *q; q++)
            ndigits += *q != '_';

         const int64_t need = bits > 0 ? ndigits * bits
            : (int64_t)(ndigits * 3.3219281) + 2;   // Digits of decimal
         if (need > width)
            width = MIN(need, MAX_NUMBER_WIDTH);
      }
   }

   bignum_t *result;
   bignum_scratch(width, issigned, 1, &result);

   vlog_radix_t radix = RADIX_DEC;
   switch (*p) {
   case 'B':
   case 'b': radix = RADIX_BIN; p++; break;
   case 'O':
   case 'o': radix = RADIX_OCT; p++; break;
   case 'H':
   case 'h': radix = RADIX_HEX; p++; break;
   case 'D':
   case 'd': radix = RADIX_DEC; p++; break;
   default: result->issigned = true; break;
   }

   if (*p == '_')
      error_at(loc, "number cannot start with an underscore");

   // Skip optional spaces after the radix
   while (isspace_iso88591(*p))
      p++;

   if (unsized && (*p == 'x' || *p == 'X' || *p == 'z' || *p == 'Z'
                    || *p == '?'))
      result->issigned = true;

   if (radix == RADIX_DEC) {
      bool is_x_digit = false;
      switch (*p) {
      case 'X':
      case 'x':
         is_x_digit = true;
      case '?':
      case 'Z':
      case 'z':
         p++;
         for (int bit = 0; bit < width; bit++) {
            if (is_x_digit)
               bignum_set_abit(result, bit, 1);
            bignum_set_bbit(result, bit, 1);
         }
         while (*p == '_')
            p++;
         if (*p != '\0')
            error_at(loc, "invalid character '%c' in decimal number %s",
                     *p, str);
         break;
      default:
         {
            // Only the words that hold a part of the value so far are
            // multiplied, so a short literal of a wide size costs little
            int nused = 0;
            for (; *p; p++) {
               switch (*p) {
               case '0'...'9':
                  vec2_mul_add_small(width, result->words, &nused,
                                     10, *p - '0');
                  break;
               case '_':
                  continue;
               default:
                  error_at(loc, "invalid character '%c' in decimal number %s",
                           *p, str);
               }
            }

            if (unsized) {
               int mag_bits = 0;
               for (int i = nused - 1; i >= 0; i--) {
                  if (result->words[i] != 0) {
                     mag_bits = i * 64 + (64 - __builtin_clzll(result->words[i]));
                     break;
                  }
               }

               const int need = MAX(32, mag_bits + (result->issigned ? 1 : 0));
               if (need < width) {
                  const int new_nwords = BIGNUM_WORDS(need);
                  if (new_nwords < bignum_words(result))
                     memset(result->words + new_nwords, 0,
                            new_nwords * sizeof(uint64_t));
                  result->width = need;
               }
            }
         }
      }
   }
   else {
      const char *start = p;
      for (; *(p + 1); p++);

      int bit = 0;
      for (; p >= start; p--) {
         switch (radix) {
         case RADIX_BIN:
            {
               switch (*p) {
               case '0':
                  break;
               case '1':
                  bignum_set_abit(result, bit, 1);
                  break;
               case 'X':
               case 'x':
                  bignum_set_abit(result, bit, 1);
                  bignum_set_bbit(result, bit, 1);
                  break;
               case '?':
               case 'Z':
               case 'z':
                  bignum_set_bbit(result, bit, 1);
                  break;
               case '_':
                  continue;
               default:
                  error_at(loc, "invalid character '%c' in binary number %s",
                           *p, str);
               }

               if (bit >= width) {
                  warn_at(loc, "excess digits in binary constant %s", str);
                  return number_intern(result);
               }

               bit++;
            }
            break;

         case RADIX_OCT:
            {
               switch (*p) {
               case 'X':
               case 'x':
                  for (int i = 0; i < 3; i++) {
                     bignum_set_abit(result, bit + i, 1);
                     bignum_set_bbit(result, bit + i, 1);
                  }
                  break;
               case '?':
               case 'Z':
               case 'z':
                  for (int i = 0; i < 3; i++)
                     bignum_set_bbit(result, bit + i, 1);
                  break;
               case '0'...'7':
                  for (int i = 0; i < 3; i++)
                     bignum_set_abit(result, bit + i, (*p - '0') >> i);
                  break;
               case '_':
                  continue;
               default:
                  error_at(loc, "invalid character '%c' in octal number %s",
                           *p, str);
               }

               if (bit >= width) {
                  warn_at(loc, "excess digits in octal constant %s", str);
                  return number_intern(result);
               }

               bit += 3;
            }
            break;

         case RADIX_HEX:
            {
               switch (*p) {
               case 'X':
               case 'x':
                  for (int i = 0; i < 4; i++) {
                     bignum_set_abit(result, bit + i, 1);
                     bignum_set_bbit(result, bit + i, 1);
                  }
                  break;
               case '?':
               case 'Z':
               case 'z':
                  for (int i = 0; i < 4; i++)
                     bignum_set_bbit(result, bit + i, 1);
                  break;
               case '0'...'9':
                  bignum_set_nibble(result, bit, *p - '0');
                  break;
               case 'a'...'f':
                  bignum_set_nibble(result, bit, 10 + *p - 'a');
                  break;
               case 'A'...'F':
                  bignum_set_nibble(result, bit, 10 + *p - 'A');
                  break;
               case '_':
                  continue;
               default:
                  error_at(loc, "invalid character '%c' in hex number %s",
                           *p, str);
               }

               if (bit >= width) {
                  warn_at(loc, "excess digits in hex constant %s", str);
                  return number_intern(result);
               }

               bit += 4;
            }
            break;

         default:
            should_not_reach_here();
         }
      }

      for (; bit < width; bit++) {
         switch (*start) {
         case 'x':
         case 'X':
            bignum_set_abit(result, bit, 1);
            bignum_set_bbit(result, bit, 1);
            break;
         case 'z':
         case 'Z':
         case '?':
            bignum_set_abit(result, bit, 0);
            bignum_set_bbit(result, bit, 1);
            break;
         default:
            break;
         }
      }
   }

   return number_intern(result);
}

number_t number_from_string(const char *bytes, size_t len)
{
   const int width = 8 * len;
   bignum_t *result;
   bignum_scratch(width, false, 1, &result);

   const char *p = bytes;
   for (int bit = width - 8; p < bytes + len; p++, bit -= 8) {
      const uint8_t byte = *p;
      bignum_set_nibble(result, bit, byte);
      bignum_set_nibble(result, bit + 4, byte >> 4);
   }

   return number_intern(result);
}

number_t number_from_int(int64_t value)
{
   int width = 32;
   if (value < INT32_MIN || value > INT32_MAX) {
      const uint64_t mag = value < 0
         ? (uint64_t)(-(value + 1)) + 1 : (uint64_t)value;
      const int bits = 64 - __builtin_clzll(mag);
      const bool exact_pow2 = (mag & (mag - 1)) == 0;
      width = (value < 0 && exact_pow2) ? bits : bits + 1;
   }

   bignum_t *result;
   bignum_scratch(width, true, 1, &result);

   bignum_abits(result)[0] = value;
   bignum_bbits(result)[0] = 0;

   return number_intern(result);
}

number_t number_from_bool(bool value)
{
   bignum_t *result;
   bignum_scratch(1, false, 1, &result);

   bignum_abits(result)[0] = value;
   bignum_bbits(result)[0] = 0;

   return number_intern(result);
}

number_t number_from_logic(vlog_logic_t value)
{
   bignum_t *result;
   bignum_scratch(1, false, 1, &result);

   bignum_abits(result)[0] = value & 1;
   bignum_bbits(result)[0] = value >> 1;

   return number_intern(result);
}

number_t number_from_jit(int width, bool issigned, jit_scalar_t abits,
                         jit_scalar_t bbits)
{
   bignum_t *result;
   bignum_scratch(width, issigned, 1, &result);

   if (width <= 64) {
      bignum_abits(result)[0] = abits.integer;
      bignum_bbits(result)[0] = bbits.integer;
   }
   else {
      const uint64_t *aptr = abits.pointer, *bptr = bbits.pointer;
      for (size_t i = 0; i < BIGNUM_WORDS(width); i++) {
         bignum_abits(result)[i] = aptr[i];
         bignum_bbits(result)[i] = bptr[i];
      }
   }

   if (width > 0 && width % 64 != 0) {
      const uint64_t mask = ~UINT64_C(0) >> (64 - width % 64);
      const int last = BIGNUM_WORDS(width) - 1;

      bignum_abits(result)[last] &= mask;
      bignum_bbits(result)[last] &= mask;
   }

   return number_intern(result);
}

number_t number_with_sign(number_t val, bool issigned)
{
   const unsigned width = number_width(val);
   if (number_signed(val) == issigned)
      return val;

   const uint64_t *abits, *bbits;
   number_get(val, &abits, &bbits);

   bignum_t *result;
   bignum_scratch(width, issigned, 1, &result);

   for (size_t i = 0; i < BIGNUM_WORDS(width); i++) {
      bignum_abits(result)[i] = abits[i];
      bignum_bbits(result)[i] = bbits[i];
   }

   return number_intern(result);
}

void number_print(number_t val, text_buf_t *tb)
{
   if (number_is_defined(val)) {
      if (val.big->width == 32 && val.big->issigned) {
         tb_printf(tb, "%"PRIi64, number_integer(val));
         return;
      }
      else if (val.big->width > 1 && val.big->width <= 32) {
         tb_printf(tb, "%u'%sd%"PRIu64, val.big->width,
                   val.big->issigned ? "s" : "", number_integer(val));
         return;
      }
   }

   tb_printf(tb, "%u'b", number_width(val));

   static const char map[] = "01zx";

   if (val.big->width > 0) {
      const vlog_logic_t bit0 = number_bit(val, val.big->width - 1);
      if (bit0 == LOGIC_X || bit0 == LOGIC_Z) {
         bool all_undef = true;
         for (int i = 0; all_undef && i < val.big->width - 1; i++)
            all_undef &= number_bit(val, i) == bit0;

         if (all_undef) {
            tb_append(tb, map[bit0]);
            return;
         }
      }
   }

   bool leading = true;
   for (int i = val.big->width - 1; i >= 0; i--) {
      const vlog_logic_t bit = number_bit(val, i);
      if (leading && bit != LOGIC_0)
         leading = false;
      else if (leading)
         continue;
      tb_append(tb, map[bit]);
   }

   if (leading)
      tb_append(tb, '0');
}

bool number_is_defined(number_t val)
{
   return bignum_is_defined(val.big);
}

int64_t number_integer(number_t val)
{
   assert(number_is_defined(val));

   const unsigned width = val.big->width;
   const uint64_t w0 = bignum_abits(val.big)[0];
   if (width <= 64) {
      if (val.big->issigned)
         return (int64_t)(w0 << (64 - width)) >> (64 - width);
      else
         return w0;
   }

   // A wider number such as 65536'h0 has its value if that fits in 64
   // bits and otherwise saturates, so that a caller which checks a range
   // or a count against a limit rejects it
   const bool neg = val.big->issigned && bignum_abit(val.big, width - 1);
   const uint64_t ext = neg ? ~UINT64_C(0) : 0;
   bool fits = ((int64_t)w0 < 0) == neg;

   const int nwords = bignum_words(val.big);
   for (int i = 1; fits && i < nwords; i++) {
      const unsigned bits = i == nwords - 1 ? width - i * 64 : 64;
      const uint64_t mask =
         bits == 64 ? ~UINT64_C(0) : (UINT64_C(1) << bits) - 1;
      fits = (bignum_abits(val.big)[i] & mask) == (ext & mask);
   }

   if (fits)
      return w0;
   else
      return neg ? INT64_MIN : INT64_MAX;
}

unsigned number_width(number_t val)
{
   return val.big->width;
}

vlog_logic_t number_bit(number_t val, unsigned n)
{
   return bignum_abit(val.big, n) | (bignum_bbit(val.big, n) << 1);
}

uint8_t number_byte(number_t val, unsigned n)
{
   assert(number_is_defined(val));
   assert(n < bignum_words(val.big) * 8);

   const uint64_t *abits = bignum_abits(val.big);
   return (abits[n / 8] >> (n * 8) % 64) & 0xff;
}

void number_word(number_t val, unsigned n, uint64_t *a, uint64_t *b)
{
   bignum_t *big = val.big;
   const unsigned width = big->width;

   uint64_t ext_a = 0, ext_b = 0;
   if (big->issigned && width > 0) {
      ext_a = -(uint64_t)bignum_abit(big, width - 1);
      ext_b = -(uint64_t)bignum_bbit(big, width - 1);
   }

   const unsigned nwords = bignum_words(big);
   if (n >= nwords) {
      *a = ext_a;
      *b = ext_b;
      return;
   }

   *a = bignum_abits(big)[n];
   *b = bignum_bbits(big)[n];

   const unsigned remainder = width % 64;
   if (remainder != 0 && n == nwords - 1) {
      const uint64_t mask = ~UINT64_C(0) << remainder;
      *a = (*a & ~mask) | (ext_a & mask);
      *b = (*b & ~mask) | (ext_b & mask);
   }
}

number_t number_slice(number_t val, unsigned offset, unsigned width,
                      bool issigned)
{
   bignum_t *result;
   bignum_scratch(width, issigned, 1, &result);

   uint64_t *dst_a = bignum_abits(result);
   uint64_t *dst_b = bignum_bbits(result);
   const size_t nwords = BIGNUM_WORDS(width);
   for (size_t i = 0; i < nwords; i++)
      dst_a[i] = dst_b[i] = 0;

   const unsigned src_width = val.big->width;
   for (unsigned i = 0; i < width && offset + i < src_width; i++) {
      if (bignum_abit(val.big, offset + i))
         dst_a[i / 64] |= UINT64_C(1) << (i % 64);
      if (bignum_bbit(val.big, offset + i))
         dst_b[i / 64] |= UINT64_C(1) << (i % 64);
   }

   return number_intern(result);
}

uint32_t number_hash(number_t n)
{
   return bignum_hash(n.big);
}

bool number_equal(number_t a, number_t b)
{
   if (a.big->width != b.big->width)
      return false;
   else if (a.big->issigned != b.big->issigned)
      return false;

   // The words are the a bits followed by the b bits
   const int nwords = 2 * bignum_words(a.big);
   for (int i = 0; i < nwords; i++) {
      if (a.big->words[i] != b.big->words[i])
         return false;
   }

   return true;
}

bool number_truthy(number_t a)
{
   const int nwords = bignum_words(a.big);
   for (int i = 0; i < nwords; i++) {
      if (bignum_bbits(a.big)[i] != 0)
         return false;
      else if (bignum_abits(a.big)[i] != 0)
         return true;
   }

   return false;
}

bool number_signed(number_t a)
{
   return a.big->issigned;
}

void number_get(number_t val, const uint64_t **abits, const uint64_t **bbits)
{
   *abits = bignum_abits(val.big);
   *bbits = bignum_bbits(val.big);
}

void number_write(number_t val, fbuf_t *f)
{
   const int64_t width = val.big->width;  // Widen
   fbuf_put_int(f, val.big->issigned ? -width : width);

   const int nwords = bignum_words(val.big);
   write_raw(val.big->words, nwords * 2  * sizeof(uint64_t), f);
}

number_t number_read(fbuf_t *f)
{
   const int64_t enc = fbuf_get_int(f);
   const unsigned width = llabs(enc);
   const int nwords = BIGNUM_WORDS(width);

   bignum_t *result;
   bignum_scratch(width, enc < 0, 1, &result);

   read_raw(result->words, nwords * 2 * sizeof(uint64_t), f);

   return number_intern(result);
}

number_t number_add(number_t a, number_t b)
{
   bignum_t *left, *right;
   bignum_for_binary(a, b, &left, &right);

   const int nwords = bignum_words(left);
   uint64_t *abits = bignum_abits(left);
   const uint64_t *rabits = bignum_abits(right);
   const uint64_t *lbbits = bignum_bbits(left);
   const uint64_t *rbbits = bignum_bbits(right);
   uint64_t *bbits = bignum_bbits(left);

   bool unknown = false;
   for (int i = 0; i < nwords; i++)
      unknown |= (lbbits[i] | rbbits[i]) != 0;

   if (unknown) {
      for (int i = 0; i < nwords; i++) {
         abits[i] = ~UINT64_C(0);
         bbits[i] = ~UINT64_C(0);
      }
   }
   else {
      uint64_t carry = 0;
      for (int i = 0; i < nwords; i++) {
         const __uint128_t sum = (__uint128_t)abits[i] + rabits[i] + carry;
         abits[i] = (uint64_t)sum;
         carry = (uint64_t)(sum >> 64);
         bbits[i] = 0;
      }
   }

   const int rem = left->width % 64;
   if (rem != 0) {
      const uint64_t mask = (UINT64_C(1) << rem) - 1;
      abits[nwords - 1] &= mask;
      bbits[nwords - 1] &= mask;
   }

   return number_intern(left);
}

static void vec2_mask(int size, uint64_t *a)
{
   uint64_t mask = ~UINT64_C(0);
   if (size % 64 != 0) mask >>= 64 - size % 64;

   a[BIGNUM_WORDS(size) - 1] &= mask;
}

static bool vec2_is_zero(int size, const uint64_t *a)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++) {
      if (a[i] != 0)
         return false;
   }

   return true;
}

void vec2_add(int size, uint64_t *a, const uint64_t *b)
{
   uint64_t carry = 0;
   for (size_t i = 0; i < BIGNUM_WORDS(size); i++) {
      uint64_t sum = a[i] + b[i];
      uint64_t c1 = (sum < a[i]);
      uint64_t sum2 = sum + carry;
      uint64_t c2 = (sum2 < sum);
      a[i] = sum2;
      carry = (c1 | c2);
   }

   vec2_mask(size, a);
}

void vec2_sub(int size, uint64_t *a, const uint64_t *b)
{
    uint64_t borrow = 0;
    for (size_t i = 0; i < BIGNUM_WORDS(size); i++) {
        uint64_t bi = b[i] + borrow;
        uint64_t new_borrow = (bi < b[i]) || (a[i] < bi);
        uint64_t diff = a[i] - bi;
        a[i] = diff;
        borrow = new_borrow;
    }

    vec2_mask(size, a);
}

void vec2_mul(int size, uint64_t *a, const uint64_t *b)
{
   if (size > 0 && size <= 64)
      a[0] *= b[0];
   else if (size > 64) {
      const int n = BIGNUM_WORDS(size);
      uint64_t *tmp LOCAL = xcalloc_array(2 * n, sizeof(uint64_t));

      for (int i = 0; i < n; i++) {
         unsigned __int128 carry = 0;
         for (int j = 0; j < n; j++) {
            unsigned __int128 t =
               (unsigned __int128)tmp[i + j] +
               (unsigned __int128)a[i] * (unsigned __int128)b[j] +
               carry;
            tmp[i + j] = (uint64_t)t;
            carry = t >> 64;
         }
         int k = i + n;
         while (carry) {
            unsigned __int128 t = (unsigned __int128)tmp[k] + (uint64_t)carry;
            tmp[k] = (uint64_t)t;
            carry = t >> 64;
            k++;
         }
      }

      memcpy(a, tmp, n * sizeof(uint64_t));
      vec2_mask(size, a);
   }
}

static void vec2_divmod(int size, uint64_t *q, uint64_t *r,
                        const uint64_t *a, const uint64_t *b)
{
   uint64_t dividend[BIGNUM_WORDS(size)];
   memcpy(dividend, a, sizeof(dividend));

   uint64_t divisor[BIGNUM_WORDS(size)];
   memcpy(divisor, b, sizeof(divisor));

   uint64_t one[BIGNUM_WORDS(size)];
   memset(one, 0, sizeof(one));
   one[0] = 1;

   memset(q, 0, BIGNUM_WORDS(size) * sizeof(uint64_t));
   memset(r, 0, BIGNUM_WORDS(size) * sizeof(uint64_t));

   for (int i = size - 1; i >= 0; i--) {
      const int iword = i / 64;
      const uint64_t ibit = UINT64_C(1) << (i % 64);

      vec2_shl(size, r, size, one);
      if (dividend[iword] & ibit)
         r[0] |= 1;

      if (!vec2_gt(size, divisor, r)) {
         vec2_sub(size, r, divisor);
         q[iword] |= ibit;
      }
   }
}

void vec2_div(int size, uint64_t *a, const uint64_t *b)
{
   if (size > 0 && size <= 64)
      a[0] /= b[0];
   else {
      uint64_t q[BIGNUM_WORDS(size)], r[BIGNUM_WORDS(size)];
      vec2_divmod(size, q, r, a, b);
      memcpy(a, q, sizeof(q));
   }
}

void vec2_mod(int size, uint64_t *a, const uint64_t *b)
{
   if (size > 0 && size <= 64)
      a[0] %= b[0];
   else {
      uint64_t q[BIGNUM_WORDS(size)], r[BIGNUM_WORDS(size)];
      vec2_divmod(size, q, r, a, b);
      memcpy(a, r, sizeof(r));
   }
}

static bool vec2_negative(int size, const uint64_t *a)
{
   if (size == 0)
      return false;
   else
      return (a[(size - 1) / 64] & (UINT64_C(1) << ((size - 1) % 64))) != 0;
}

void vec2_sdiv(int size, uint64_t *a, const uint64_t *b)
{
   if (size > 0 && size <= 64) {
      const int shift = 64 - size;
      const int64_t sa = (int64_t)(a[0] << shift) >> shift;
      const int64_t sb = (int64_t)(b[0] << shift) >> shift;
      if (sa == INT64_MIN && sb == -1)
         a[0] = (uint64_t)sa;
      else
         a[0] = sa / sb;
      vec2_mask(size, a);
   }
   else {
      const bool aneg = vec2_negative(size, a);
      const bool bneg = vec2_negative(size, b);

      uint64_t divisor[BIGNUM_WORDS(size)];
      memcpy(divisor, b, sizeof(divisor));

      if (aneg)
         vec2_neg(size, a);
      if (bneg)
         vec2_neg(size, divisor);

      vec2_div(size, a, divisor);

      if (aneg != bneg)
         vec2_neg(size, a);
   }
}

void vec2_smod(int size, uint64_t *a, const uint64_t *b)
{
   if (size > 0 && size <= 64) {
      const int shift = 64 - size;
      const int64_t sa = (int64_t)(a[0] << shift) >> shift;
      const int64_t sb = (int64_t)(b[0] << shift) >> shift;
      if (sa == INT64_MIN && sb == -1)
         a[0] = 0;
      else
         a[0] = sa % sb;
      vec2_mask(size, a);
   }
   else {
      const bool aneg = vec2_negative(size, a);
      const bool bneg = vec2_negative(size, b);

      uint64_t divisor[BIGNUM_WORDS(size)];
      memcpy(divisor, b, sizeof(divisor));

      if (aneg)
         vec2_neg(size, a);
      if (bneg)
         vec2_neg(size, divisor);

      vec2_mod(size, a, divisor);

      if (aneg)
         vec2_neg(size, a);
   }
}

void vec2_exp(int size, uint64_t *a, const uint64_t *b)
{
   uint64_t base[BIGNUM_WORDS(size)];
   memcpy(base, a, sizeof(base));

   uint64_t exp[BIGNUM_WORDS(size)];
   memcpy(exp, b, sizeof(exp));

   uint64_t one[BIGNUM_WORDS(size)];
   memset(one, 0, sizeof(one));
   one[0] = 1;

   memset(a, 0, BIGNUM_WORDS(size) * sizeof(uint64_t));
   a[0] = 1;

   while (!vec2_is_zero(size, exp)) {
      if (exp[0] & 1)
         vec2_mul(size, a, base);
      vec2_mul(size, base, base);
      vec2_shr(size, exp, size, one);
   }

   vec2_mask(size, a);
}

static uint64_t get_shift_amount(int size, const uint64_t *x)
{
   for (int i = 1; i < BIGNUM_WORDS(size); i++) {
      if (x[i] != 0)
         return UINT64_MAX;
   }

   return x[0];
}

void vec2_shl(int xsize, uint64_t *x, int ysize, const uint64_t *y)
{
   const int size = xsize;
   const int n = BIGNUM_WORDS(size);
   if (n == 0)
      return;

   const uint64_t k = get_shift_amount(ysize, y);
   if (k == 0) {
      vec2_mask(size, x);
      return;
   }

   if (k >= size) {
      for (int i = 0; i < n; i++)
         x[i] = 0;
      return;
   }

   const int s = k / 64;
   const int r = k % 64;

   if (s) {
      for (int i = n - 1; i >= 0; --i)
         x[i] = (i - s >= 0) ? x[i - s] : 0;
   }

   if (r) {
      uint64_t carry = 0;
      for (int i = s; i < n; ++i) {
         const uint64_t cur = x[i];
         x[i] = (cur << r) | carry;
         carry = cur >> (64 - r);
      }
   }

   for (int i = 0; i < s && i < n; ++i)
      x[i] = 0;

   vec2_mask(size, x);
}

void vec2_shr(int xsize, uint64_t *x, int ysize, const uint64_t *y)
{
   const int size = xsize;
   const int n = BIGNUM_WORDS(size);
   if (n == 0)
      return;

   const uint64_t k = get_shift_amount(ysize, y);
   if (k == 0) {
      vec2_mask(size, x);
      return;
   }

   if (k >= size) {
      for (int i = 0; i < n; i++)
         x[i] = 0;
      return;
   }

   const int s = k / 64;
   const int r = k % 64;

   if (s) {
      for (int i = 0; i < n; i++)
         x[i] = (i + s < n) ? x[i + s] : 0;
   }

   if (r) {
      uint64_t carry = 0;
      for (int i = n - 1; i >= 0; --i) {
         const uint64_t cur = x[i];
         x[i] = (cur >> r) | carry;
         carry = cur << (64 - r);
      }
   }

   vec2_mask(size, x);
}

void vec2_asr(int xsize, uint64_t *x, int ysize, const uint64_t *y)
{
   const int size = xsize;
   const int n = BIGNUM_WORDS(size);
   if (n == 0)
      return;

   const uint64_t k = get_shift_amount(ysize, y);
   if (k == 0) {
      vec2_mask(size, x);
      return;
   }

   const bool negative = vec2_negative(size, x);
   const uint64_t fill = negative ? ~UINT64_C(0) : 0;

   const int64_t total_bits = size;
   if (k >= total_bits) {
      for (int i = 0; i < n; i++)
         x[i] = fill;
      vec2_mask(size, x);
      return;
   }

   const int s = k / 64;
   const int r = k % 64;

   if (negative && size % 64 != 0)
      x[n - 1] |= ~UINT64_C(0) << (size % 64);

   if (s) {
      for (int i = 0; i < n; i++)
         x[i] = (i + s < n) ? x[i + s] : fill;
   }

   if (r) {
      uint64_t carry = fill << (64 - r);
      for (int i = n - 1; i >= 0; --i) {
         const uint64_t cur = x[i];
         x[i] = (cur >> r) | carry;
         carry = cur << (64 - r);
      }
   }

   vec2_mask(size, x);
}

void vec2_neg(int size, uint64_t *a)
{
   if (size <= 64)
      a[0] = -a[0];
   else {
      uint64_t carry = 1;
      for (int i = 0; i < BIGNUM_WORDS(size); i++) {
         a[i] = ~a[i] + carry;
         if (carry && a[i] != 0)
            carry = 0;
      }
   }

   vec2_mask(size, a);
}

void vec2_inv(int size, uint64_t *a)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++)
      a[i] = ~a[i];

   vec2_mask(size, a);
}

int vec2_and1(int size, const uint64_t *a)
{
   int result = 1;
   for (int i = 0; i < size / 64; i++)
      result &= (a[i] == ~UINT64_C(0));

   if (size % 64 != 0)
      result &= (a[BIGNUM_WORDS(size) - 1] == ~UINT64_C(0) >> (-size & 63));

   return result;
}

int vec2_or1(int size, const uint64_t *a)
{
   int result = 0;
   for (int i = 0; i < BIGNUM_WORDS(size); i++)
      result |= (a[i] != 0);

   return result;
}

void vec2_and2(int size, uint64_t *a, const uint64_t *b)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++)
      a[i] &= b[i];
}

void vec2_or2(int size, uint64_t *a, const uint64_t *b)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++)
      a[i] |= b[i];
}

void vec2_xor2(int size, uint64_t *a, const uint64_t *b)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++)
      a[i] ^= b[i];
}

static int vec2_cmp(int size, const uint64_t *a, const uint64_t *b)
{
   for (int i = BIGNUM_WORDS(size) - 1; i >= 0; i--) {
      if (a[i] > b[i])
         return 1;
      else if (a[i] < b[i])
         return -1;
   }

   return 0;
}

static int vec2_scmp(int size, const uint64_t *a, const uint64_t *b)
{
   if (size == 0)
      return 0;

   if (size <= 64) {
      const int shift = 64 - size;
      return ((int64_t)(a[0] << shift) > (int64_t)(b[0] << shift))
         - ((int64_t)(a[0] << shift) < (int64_t)(b[0] << shift));
   }

   const uint64_t sign = UINT64_C(1) << ((size - 1) % 64);
   const bool aneg = (a[(size - 1) / 64] & sign) != 0;
   const bool bneg = (b[(size - 1) / 64] & sign) != 0;

   if (aneg != bneg)
      return aneg ? -1 : 1;
   else
      return vec2_cmp(size, a, b);
}

int vec2_gt(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_cmp(size, a, b) > 0;
}

int vec2_sgt(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_scmp(size, a, b) > 0;
}

int vec2_lt(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_cmp(size, a, b) < 0;
}

int vec2_slt(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_scmp(size, a, b) < 0;
}

int vec2_le(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_cmp(size, a, b) <= 0;
}

int vec2_sle(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_scmp(size, a, b) <= 0;
}

int vec2_ge(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_cmp(size, a, b) >= 0;
}

int vec2_sge(int size, const uint64_t *a, const uint64_t *b)
{
   return vec2_scmp(size, a, b) >= 0;
}

int vec2_not(int size, const uint64_t *x)
{
   for (int i = BIGNUM_WORDS(size) - 1; i >= 0; i--) {
      if (x[i] != 0)
         return 0;
   }

   return 1;
}

void vec2_itoa(int size, const uint64_t *a, bool is_signed, text_buf_t *tb)
{
   if (size <= 64) {
      if (is_signed) {
         int64_t sext = a[0];
         if (size > 1 && size < 64 && (sext & (UINT64_C(1) << (size - 1))))
            sext |= ~UINT64_C(0) << size;

         tb_printf(tb, "%"PRIi64, sext);
      }
      else
         tb_printf(tb, "%"PRIu64, a[0]);
   }
   else {
      const int n = BIGNUM_WORDS(size);
      const bool negative = is_signed && vec2_negative(size, a);
      const int maxdigits = ((size * 1233) >> 12) + 1;

      if (negative)
         tb_append(tb, '-');

      uint64_t *tmp LOCAL = xmalloc_array(n, sizeof(uint64_t));
      memcpy(tmp, a, n * sizeof(uint64_t));

      if (negative)
         vec2_neg(size, tmp);

      // Divide by the largest power of ten in 64 bits at a time
      const uint64_t base = UINT64_C(10000000000000000000);
      const int maxchunks = maxdigits / 19 + 2;
      uint64_t *chunks LOCAL = xmalloc_array(maxchunks, sizeof(uint64_t));
      int nchunks = 0;

      int top = n;
      while (top > 0 && tmp[top - 1] == 0)
         top--;

      while (top > 0) {
         unsigned __int128 rem = 0;
         for (int i = top - 1; i >= 0; i--) {
            const unsigned __int128 cur = (rem << 64) | tmp[i];
            tmp[i] = cur / base;
            rem = cur % base;
         }

         assert(nchunks < maxchunks);
         chunks[nchunks++] = rem;

         while (top > 0 && tmp[top - 1] == 0)
            top--;
      }

      if (nchunks == 0)
         tb_append(tb, '0');
      else {
         tb_printf(tb, "%"PRIu64, chunks[nchunks - 1]);
         for (int i = nchunks - 2; i >= 0; i--)
            tb_printf(tb, "%019"PRIu64, chunks[i]);
      }
   }
}

double vec4_itor(int size, bool is_signed, const uint64_t *a,
                 const uint64_t *b)
{
   if (size <= 0)
      return 0.0;

   const uint64_t smask = UINT64_C(1) << ((size - 1) % 64);
   const bool neg = is_signed
      && !(b[(size - 1) / 64] & smask) && !!(a[(size - 1) / 64] & smask);

   if (neg) {
      // Exact two's complement magnitude: find lowest 1-bit (treating X/Z as 0)
      int low1 = -1;
      for (int i = 0; i < size; i++) {
         const uint64_t mask = UINT64_C(1) << (i % 64);
         if (!(b[i / 64] & mask) && !!(a[i / 64] & mask)) {
            low1 = i;
            break;
         }
      }

      double mag = 0.0;
      for (int i = size - 1; i >= 0; i--) {
         mag *= 2.0;
         if (i > low1) {
            const uint64_t mask = UINT64_C(1) << (i % 64);
            const bool bit = !(b[i / 64] & mask) && !!(a[i / 64] & mask);
            if (!bit)
               mag += 1.0;
         }
         else if (i == low1)
            mag += 1.0;
      }

      return -mag;
   }

   double result = 0.0;
   for (int i = size - 1; i >= 0; i--) {
      result *= 2.0;
      const uint64_t mask = UINT64_C(1) << (i % 64);
      if (!(b[i / 64] & mask) && !!(a[i / 64] & mask))
         result += 1.0;
   }

   return result;
}

static void vec4_make_undef(int size, uint64_t *a, uint64_t *b)
{
  for (int i = 0; i < BIGNUM_WORDS(size); i++) {
      b[i] = a[i] = ~UINT64_C(0);
      if ((i + 1) * 64 > size) {
         a[i] >>= 64 - size % 64;
         b[i] >>= 64 - size % 64;
      }
   }
}

static bool vec4_defined(int size, const uint64_t *xb, const uint64_t *yb)
{
   bool is_defined = true;
   for (int i = 0; i < BIGNUM_WORDS(size); i++)
      is_defined &= xb[i] == 0 && (yb == NULL || yb[i] == 0);

   return is_defined;
}

static bool vec4_arith_defined(int size, uint64_t *xa, uint64_t *xb,
                               const uint64_t *ya, const uint64_t *yb)
{
   if (vec4_defined(size, xb, yb))
      return true;

   vec4_make_undef(size, xa, xb);
   return false;
}

void vec4_add(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2))
      vec2_add(size, a1, a2);
}

void vec4_sub(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2))
      vec2_sub(size, a1, a2);
}

void vec4_mul(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2))
      vec2_mul(size, a1, a2);
}

void vec4_div(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2)) {
      if (vec2_is_zero(size, a2))
         vec4_make_undef(size, a1, b1);
      else
         vec2_div(size, a1, a2);
   }
}

void vec4_mod(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2)) {
      if (vec2_is_zero(size, a2))
         vec4_make_undef(size, a1, b1);
      else
         vec2_mod(size, a1, a2);
   }
}

void vec4_sdiv(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
               const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2)) {
      if (vec2_is_zero(size, a2))
         vec4_make_undef(size, a1, b1);
      else
         vec2_sdiv(size, a1, a2);
   }
}

void vec4_smod(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
               const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2)) {
      if (vec2_is_zero(size, a2))
         vec4_make_undef(size, a1, b1);
      else
         vec2_smod(size, a1, a2);
   }
}

void vec4_exp(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (vec4_arith_defined(size, a1, b1, a2, b2))
      vec2_exp(size, a1, a2);
}

void vec4_sexp(int size, bool base_signed, uint64_t *a1, uint64_t *b1,
               const uint64_t *a2, const uint64_t *b2)
{
   // The exponent is signed (11.4.3)

   if (!vec4_arith_defined(size, a1, b1, a2, b2))
      return;

   const int nwords = BIGNUM_WORDS(size);
   const int top = (size - 1) % 64;
   if (!((a2[nwords - 1] >> top) & 1)) {
      vec2_exp(size, a1, a2);
      return;
   }

   // A negative exponent
   bool is_zero = true, is_one = a1[0] == 1, is_ones = true;
   for (int i = 0; i < nwords; i++) {
      const uint64_t mask = (i == nwords - 1 && top != 63)
         ? (UINT64_C(1) << (top + 1)) - 1 : ~UINT64_C(0);
      if (a1[i] & mask)
         is_zero = false;
      if ((a1[i] & mask) != mask)
         is_ones = false;
      if (i > 0 && a1[i] != 0)
         is_one = false;
   }

   const bool odd = a2[0] & 1;
   if (is_zero)
      vec4_make_undef(size, a1, b1);
   else if (is_one)
      ;   // One
   else if (base_signed && is_ones) {
      // Minus one is one if the exponent is even
      if (!odd) {
         memset(a1, 0, nwords * sizeof(uint64_t));
         a1[0] = 1;
      }
   }
   else
      memset(a1, 0, nwords * sizeof(uint64_t));

   vec2_mask(size, a1);
}

void vec4_shl(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (!vec4_defined(size, b2, NULL))
      vec4_make_undef(size, a1, b1);
   else {
      vec2_shl(size, a1, size, a2);
      vec2_shl(size, b1, size, a2);
   }
}

void vec4_shr(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (!vec4_defined(size, b2, NULL))
      vec4_make_undef(size, a1, b1);
   else {
      vec2_shr(size, a1, size, a2);
      vec2_shr(size, b1, size, a2);
   }
}

void vec4_asr(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   if (!vec4_defined(size, b2, NULL))
      vec4_make_undef(size, a1, b1);
   else {
      vec2_asr(size, a1, size, a2);
      vec2_asr(size, b1, size, a2);
   }
}

void vec4_inv(int size, uint64_t *a, uint64_t *b)
{
   vec2_inv(size, a);
   vec2_or2(size, a, b);
}

void vec4_and2(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
               const uint64_t *b2)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++) {
      const uint64_t lmaybe1 = a1[i] | b1[i];
      const uint64_t rmaybe1 = a2[i] | b2[i];
      const uint64_t bx = (b1[i] & rmaybe1) | (b2[i] & lmaybe1);

      a1[i] = (a1[i] & a2[i]) | bx;
      b1[i] = bx;
   }
}

void vec4_or2(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
              const uint64_t *b2)
{
   for (int i = 0; i < BIGNUM_WORDS(size); i++) {
      const uint64_t lknown1 = a1[i] & ~b1[i];
      const uint64_t rknown1 = a2[i] & ~b2[i];
      const uint64_t bx = (b1[i] & ~rknown1) | (b2[i] & ~lknown1);

      a1[i] = a1[i] | a2[i] | bx;
      b1[i] = bx;
   }
}

void vec4_xor2(int size, uint64_t *a1, uint64_t *b1, const uint64_t *a2,
               const uint64_t *b2)
{
   vec2_xor2(size, a1, a2);
   vec2_or2(size, b1, b2);
   vec2_or2(size, a1, b1);
}

void vec4_neg(int size, uint64_t *xa, uint64_t *xb)
{
   if (vec4_defined(size, xb, NULL))
      vec2_neg(size, xa);
   else
      vec4_make_undef(size, xa, xb);
}

#define VEC4_CMP_OP(name)                                               \
   vlog_logic_t vec4_##name(int size, const uint64_t *xa,               \
                            const uint64_t *xb, const uint64_t *ya,     \
                            const uint64_t *yb)                         \
   {                                                                    \
      if (vec4_defined(size, xb, yb))                                   \
         return vec2_##name(size, xa, ya) ? LOGIC_1 : LOGIC_0;          \
      else                                                              \
         return LOGIC_X;                                                \
   }                                                                    \
                                                                        \
   vlog_logic_t vec4_s##name(int size, const uint64_t *xa,              \
                             const uint64_t *xb, const uint64_t *ya,    \
                             const uint64_t *yb)                        \
   {                                                                    \
      if (vec4_defined(size, xb, yb))                                   \
         return vec2_s##name(size, xa, ya) ? LOGIC_1 : LOGIC_0;         \
      else                                                              \
         return LOGIC_X;                                                \
   }

VEC4_CMP_OP(gt);
VEC4_CMP_OP(lt);
VEC4_CMP_OP(ge);
VEC4_CMP_OP(le);

vlog_logic_t vec4_logand(int size, const uint64_t *xa, const uint64_t *xb,
                         const uint64_t *ya, const uint64_t *yb)
{
   bool xtrue = false, ytrue = false, yfalse = true, xfalse = true;
   for (int i = 0; i < BIGNUM_WORDS(size); i++) {
      if ((xa[i] | xb[i]) != 0)  xfalse = false;
      if ((ya[i] | yb[i]) != 0)  yfalse = false;
      if ((xa[i] & ~xb[i]) != 0) xtrue = true;
      if ((ya[i] & ~yb[i]) != 0) ytrue = true;
   }

   if (xtrue && ytrue)
      return LOGIC_1;
   else if (xfalse || yfalse)
      return LOGIC_0;
   else
      return LOGIC_X;
}

vlog_logic_t vec4_logor(int size, const uint64_t *xa, const uint64_t *xb,
                        const uint64_t *ya, const uint64_t *yb)
{
   bool xtrue = false, ytrue = false, yfalse = true, xfalse = true;
   for (int i = 0; i < BIGNUM_WORDS(size); i++) {
      if ((xa[i] | xb[i]) != 0)  xfalse = false;
      if ((ya[i] | yb[i]) != 0)  yfalse = false;
      if ((xa[i] & ~xb[i]) != 0) xtrue = true;
      if ((ya[i] & ~yb[i]) != 0) ytrue = true;
   }

   if (xtrue || ytrue)
      return LOGIC_1;
   else if (xfalse && yfalse)
      return LOGIC_0;
   else
      return LOGIC_X;
}

vlog_logic_t vec4_not(int size, const uint64_t *a, const uint64_t *b)
{
   vlog_logic_t result = LOGIC_1;

   for (int i = BIGNUM_WORDS(size) - 1; i >= 0; i--) {
      if ((a[i] & ~b[i]) != 0)
         return LOGIC_0;
      else if (b[i] != 0)
         result = LOGIC_X;
   }

   return result;
}
