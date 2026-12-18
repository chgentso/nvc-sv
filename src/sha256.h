//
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

#ifndef _SHA256_H
#define _SHA256_H

#include "prim.h"
#include "util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
   uint32_t state[8];
   uint64_t bitlen;
   uint8_t  buf[64];
   size_t   buflen;
} sha256_t;

void sha256_init(sha256_t *ctx);
void sha256_update_slow(sha256_t *ctx, const void *data, size_t len);
void sha256_final(sha256_t *ctx, uint8_t out[32]);
void sha256_hash(const void *data, size_t len, uint8_t out[32]);

static inline void sha256_update(sha256_t *ctx, const void *data, size_t len)
{
   // Keys are built from many small fields: append those to the buffer
   if (likely(ctx->buflen + len < sizeof(ctx->buf))) {
      memcpy(ctx->buf + ctx->buflen, data, len);
      ctx->buflen += len;
      ctx->bitlen += (uint64_t)len * 8;
   }
   else
      sha256_update_slow(ctx, data, len);
}

static inline void sha256_u8(sha256_t *ctx, uint8_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void sha256_u16(sha256_t *ctx, uint16_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void sha256_u32(sha256_t *ctx, uint32_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void sha256_u64(sha256_t *ctx, uint64_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void sha256_str(sha256_t *ctx, const char *s)
{
   const uint32_t len = s != NULL ? (uint32_t)strlen(s) : 0;
   sha256_u32(ctx, len);
   if (len > 0)
      sha256_update(ctx, s, len);
}

#endif  // _SHA256_H
