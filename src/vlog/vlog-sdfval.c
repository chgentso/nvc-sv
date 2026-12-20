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

#include "util.h"
#include "diag.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-sdfval.h"

#include <assert.h>
#include <string.h>

typedef struct {
   uint32_t magic;
   uint8_t  version;
   uint8_t  reserved[3];
   uint32_t nrecs;
} sdfval_wire_hdr_t;

typedef struct {
   uint8_t  kind;
   uint8_t  flags;
   uint16_t present;
   int32_t  target;
   int32_t  dst_bit;
   int32_t  src_bit;
} sdfval_wire_rec_t;

STATIC_ASSERT(sizeof(sdfval_wire_hdr_t) == 12);
STATIC_ASSERT(sizeof(sdfval_wire_rec_t) == 16);

static bool sdfval_kind_valid(uint8_t kind)
{
   switch (kind) {
   case VLOG_SDFVAL_IOPATH:
   case VLOG_SDFVAL_PULSE:
   case VLOG_SDFVAL_DEVICE:
   case VLOG_SDFVAL_NET:
   case VLOG_SDFVAL_TCHECK:
   case VLOG_SDFVAL_PATCH_UID:
      return true;
   default:
      return false;
   }
}

uint8_t *vlog_sdfval_encode_buf(const vlog_sdfval_rec_t *recs, uint32_t nrecs,
                                size_t *out_len)
{
   size_t total = sizeof(sdfval_wire_hdr_t);

   for (uint32_t i = 0; i < nrecs; i++) {
      const vlog_sdfval_rec_t *r = &(recs[i]);
      assert(sdfval_kind_valid(r->kind));

      const uint16_t mask = r->present & ((1u << VLOG_SDFVAL_MAX_VALS) - 1u);
      unsigned nvals = 0;
      bool uniform = true;
      int64_t first = 0;
      for (unsigned t = 0; t < VLOG_SDFVAL_MAX_VALS; t++) {
         if (!(mask & (1u << t)))
            continue;
         if (nvals == 0)
            first = r->vals[t];
         else if (r->vals[t] != first)
            uniform = false;
         nvals++;
      }

      const unsigned ncopy = (nvals == 0) ? 0u : (uniform ? 1u : nvals);
      total += sizeof(sdfval_wire_rec_t) + (size_t)ncopy * sizeof(int64_t);
   }

   uint8_t *buf = xmalloc(total);
   uint8_t *wp = buf;

   const sdfval_wire_hdr_t hdr = {
      .magic    = VLOG_SDFVAL_MAGIC,
      .version  = VLOG_SDFVAL_VERSION,
      .reserved = { 0, 0, 0 },
      .nrecs    = nrecs,
   };
   memcpy(wp, &hdr, sizeof(hdr));
   wp += sizeof(hdr);

   for (uint32_t i = 0; i < nrecs; i++) {
      const vlog_sdfval_rec_t *r = &(recs[i]);
      const uint16_t mask = r->present & ((1u << VLOG_SDFVAL_MAX_VALS) - 1u);

      int64_t packed[VLOG_SDFVAL_MAX_VALS];
      unsigned nvals = 0;
      bool uniform = true;
      for (unsigned t = 0; t < VLOG_SDFVAL_MAX_VALS; t++) {
         if (!(mask & (1u << t)))
            continue;
         if (nvals > 0 && r->vals[t] != packed[0])
            uniform = false;
         packed[nvals++] = r->vals[t];
      }

      const uint8_t wire_flags = (uint8_t)(
         (r->flags & ~VLOG_SDFVAL_F_UNIFORM)
         | (nvals > 0 && uniform ? VLOG_SDFVAL_F_UNIFORM : 0));

      const sdfval_wire_rec_t rhdr = {
         .kind    = r->kind,
         .flags   = wire_flags,
         .present = mask,
         .target  = r->target,
         .dst_bit = r->dst_bit,
         .src_bit = r->src_bit,
      };
      memcpy(wp, &rhdr, sizeof(rhdr));
      wp += sizeof(rhdr);

      if (nvals > 0) {
         const unsigned ncopy = uniform ? 1u : nvals;
         memcpy(wp, packed, (size_t)ncopy * sizeof(int64_t));
         wp += (size_t)ncopy * sizeof(int64_t);
      }
   }

   assert((size_t)(wp - buf) == total);
   *out_len = total;
   return buf;
}

vlog_node_t vlog_sdfval_encode_node(const vlog_sdfval_rec_t *recs,
                                    uint32_t nrecs)
{
   size_t len = 0;
   uint8_t *buf LOCAL = vlog_sdfval_encode_buf(recs, nrecs, &len);

   vlog_node_t blob = vlog_new(V_STRING);
   vlog_set_number(blob, number_from_string((const char *)buf, len));
   return blob;
}

vlog_sdfval_status_t vlog_sdfval_decode_buf(const uint8_t *buf, size_t len,
                                            vlog_sdfval_rec_t **out_recs,
                                            uint32_t *out_nrecs)
{
   *out_recs = NULL;
   *out_nrecs = 0;

   if (buf == NULL || len < sizeof(sdfval_wire_hdr_t))
      return VLOG_SDFVAL_ERR_TRUNCATED;

   sdfval_wire_hdr_t hdr;
   memcpy(&hdr, buf, sizeof(hdr));
   if (hdr.magic != VLOG_SDFVAL_MAGIC)
      return VLOG_SDFVAL_ERR_MAGIC;
   if (hdr.version != VLOG_SDFVAL_VERSION)
      return VLOG_SDFVAL_ERR_VERSION;

   if (hdr.nrecs == 0)
      return VLOG_SDFVAL_OK;

   // Reject absurd counts before allocating
   const size_t min_bytes = sizeof(sdfval_wire_hdr_t)
      + (size_t)hdr.nrecs * sizeof(sdfval_wire_rec_t);
   if (min_bytes > len)
      return VLOG_SDFVAL_ERR_TRUNCATED;

   vlog_sdfval_rec_t *recs = xcalloc_array(hdr.nrecs, sizeof(vlog_sdfval_rec_t));
   size_t pos = sizeof(sdfval_wire_hdr_t);

   for (uint32_t i = 0; i < hdr.nrecs; i++) {
      if (pos + sizeof(sdfval_wire_rec_t) > len) {
         free(recs);
         return VLOG_SDFVAL_ERR_TRUNCATED;
      }

      sdfval_wire_rec_t rhdr;
      memcpy(&rhdr, buf + pos, sizeof(rhdr));
      pos += sizeof(rhdr);

      if (!sdfval_kind_valid(rhdr.kind)) {
         free(recs);
         return VLOG_SDFVAL_ERR_KIND;
      }

      const uint16_t mask = rhdr.present & ((1u << VLOG_SDFVAL_MAX_VALS) - 1u);
      const bool uniform = !!(rhdr.flags & VLOG_SDFVAL_F_UNIFORM);

      recs[i].kind    = rhdr.kind;
      recs[i].flags   = (uint8_t)(rhdr.flags & ~VLOG_SDFVAL_F_UNIFORM);
      recs[i].present = mask;
      recs[i].target  = rhdr.target;
      recs[i].dst_bit = rhdr.dst_bit;
      recs[i].src_bit = rhdr.src_bit;

      if (mask == 0)
         continue;

      if (uniform) {
         if (pos + sizeof(int64_t) > len) {
            free(recs);
            return VLOG_SDFVAL_ERR_TRUNCATED;
         }
         int64_t v = 0;
         memcpy(&v, buf + pos, sizeof(int64_t));
         pos += sizeof(int64_t);
         for (unsigned t = 0; t < VLOG_SDFVAL_MAX_VALS; t++) {
            if (mask & (1u << t))
               recs[i].vals[t] = v;
         }
      }
      else {
         for (unsigned t = 0; t < VLOG_SDFVAL_MAX_VALS; t++) {
            if (!(mask & (1u << t)))
               continue;
            if (pos + sizeof(int64_t) > len) {
               free(recs);
               return VLOG_SDFVAL_ERR_TRUNCATED;
            }
            memcpy(&recs[i].vals[t], buf + pos, sizeof(int64_t));
            pos += sizeof(int64_t);
         }
      }
   }

   *out_recs = recs;
   *out_nrecs = hdr.nrecs;
   return VLOG_SDFVAL_OK;
}

bool vlog_sdfval_decode_node(vlog_node_t blob, vlog_sdfval_rec_t **out_recs,
                             uint32_t *out_nrecs)
{
   *out_recs = NULL;
   *out_nrecs = 0;

   if (blob == NULL || vlog_kind(blob) != V_STRING)
      return false;

   number_t num = vlog_number(blob);
   const size_t len = number_width(num) / 8;
   if (len < sizeof(sdfval_wire_hdr_t))
      return false;

   uint8_t *buf LOCAL = xmalloc(len);
   for (size_t i = 0; i < len; i++)
      buf[i] = number_byte(num, (unsigned)(len - 1 - i));

   const vlog_sdfval_status_t st =
      vlog_sdfval_decode_buf(buf, len, out_recs, out_nrecs);
   if (st == VLOG_SDFVAL_OK)
      return *out_nrecs > 0;
   else if (st == VLOG_SDFVAL_ERR_MAGIC)
      return false;
   else if (st == VLOG_SDFVAL_ERR_VERSION) {
      sdfval_wire_hdr_t hdr;
      memcpy(&hdr, buf, sizeof(hdr));
      fatal_trace("SDF override record version mismatch: found v%u, expected v%u "
                  "(re-elaborate the design)", hdr.version, VLOG_SDFVAL_VERSION);
   }
   else
      fatal_trace("corrupt SDF override record blob: %s",
                  vlog_sdfval_strerror(st));
}

bool vlog_sdfval_decode_map(vlog_node_t map, vlog_sdfval_rec_t **out_recs,
                            uint32_t *out_nrecs)
{
   *out_recs = NULL;
   *out_nrecs = 0;

   const int np = vlog_params(map);
   for (int i = 0; i < np; i++) {
      vlog_node_t p = vlog_param(map, i);
      if (vlog_kind(p) == V_STRING)
         return vlog_sdfval_decode_node(p, out_recs, out_nrecs);
   }
   return false;
}

bool vlog_sdfval_decode_block(tree_t block, vlog_sdfval_rec_t **out_recs,
                              uint32_t *out_nrecs)
{
   *out_recs = NULL;
   *out_nrecs = 0;

   const int np = tree_params(block);
   for (int i = 0; i < np; i++) {
      tree_t p = tree_param(block, i);
      if (tree_kind(p) != T_PARAM)
         continue;
      tree_t val = tree_value(p);
      if (tree_kind(val) != T_VERILOG)
         continue;
      vlog_node_t v = tree_vlog(val);
      if (vlog_kind(v) == V_STRING
          && vlog_sdfval_decode_node(v, out_recs, out_nrecs))
         return true;
   }
   return false;
}

const char *vlog_sdfval_strerror(vlog_sdfval_status_t status)
{
   switch (status) {
   case VLOG_SDFVAL_OK:            return "ok";
   case VLOG_SDFVAL_ERR_MAGIC:     return "bad magic";
   case VLOG_SDFVAL_ERR_VERSION:   return "version mismatch";
   case VLOG_SDFVAL_ERR_TRUNCATED: return "truncated record blob";
   case VLOG_SDFVAL_ERR_KIND:      return "unknown record kind";
   default:                        return "unknown error";
   }
}
