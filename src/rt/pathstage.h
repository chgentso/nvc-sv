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

#ifndef _RT_PATHSTAGE_H
#define _RT_PATHSTAGE_H

#include "prim.h"
#include "rt/defs.h"
#include "util.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Unpacked strong-strength mask for Verilog net values (matches ST_STRONG)
#define RT_PD_ST_STRONG  0xd8u

// 12-value transition indices (IEEE 1800-2017 Table 30-2 / 30.5.2)
enum {
   RT_PD_01 = 0,
   RT_PD_10 = 1,
   RT_PD_0Z = 2,
   RT_PD_Z1 = 3,
   RT_PD_1Z = 4,
   RT_PD_Z0 = 5,
   RT_PD_0X = 6,
   RT_PD_X1 = 7,
   RT_PD_1X = 8,
   RT_PD_X0 = 9,
   RT_PD_XZ = 10,
   RT_PD_ZX = 11,
   RT_PD_COUNT = 12,
};

// Stage kinds (R5)
enum {
   RT_PD_KIND_PORT = 0,  // Output port module path stage (IOPATH / DEVICE)
   RT_PD_KIND_NET  = 1,  // Input port / interconnect net delay stage (PORT / INTERCONNECT)
};

// Flags on rt_path_shape_hdr_t (structural, shared across instances: R1)
#define RT_PD_SHAPE_ALL_FULL      (1u << 0)  // All paths reach all output bits identically
#define RT_PD_SHAPE_HAS_COND      (1u << 1)  // At least one conditional path
#define RT_PD_SHAPE_HAS_IFNONE    (1u << 2)  // At least one ifnone path
#define RT_PD_SHAPE_HAS_STAMPS    (1u << 3)  // At least one edge-sensitive path
#define RT_PD_SHAPE_LATE_INIT     (1u << 4)  // Created after instance init (reads locals)

// Flags on rt_path_vals_hdr_t (per-instance value slice: R1, R2, R3)
#define RT_PD_VALS_UNIFORM_TRANS  (1u << 0)  // Every entry has d[0] == ... == d[11]
#define RT_PD_VALS_ALL_SAME_DLY   (1u << 1)  // Every entry has identical delay & reject
#define RT_PD_VALS_UNIFORM_REJECT (1u << 2)  // Every entry has identical reject limit
#define RT_PD_VALS_HAS_ZERO_DLY   (1u << 3)  // At least one entry has d == 0
#define RT_PD_VALS_ALL_ZERO       (1u << 4)  // All entries have d == 0 (inert)
#define RT_PD_VALS_PER_INST       (1u << 5)  // Entries indexed by inst_idx (else path_idx)

// Value class tags (R2: distinct int64 fs values per entry)
enum {
   RT_PD_CLASS_1  = 1,   // 1 value: all 12 transitions equal v[0]
   RT_PD_CLASS_2  = 2,   // 2 values: (rise, fall) per Table 30-2
   RT_PD_CLASS_3  = 3,   // 3 values: (rise, fall, turnoff)
   RT_PD_CLASS_6  = 6,   // 6 values: (01, 10, 0z, z1, 1z, z0)
   RT_PD_CLASS_12 = 12,  // 12 values: all 12 transitions explicit
};

// Path condition kinds
enum {
   RT_PD_COND_NONE   = 0,  // Unconditional
   RT_PD_COND_IFNONE = 1,  // ifnone (enabled iff no competing conditional path is enabled)
   RT_PD_COND_THUNK  = 2,  // General condition: bit cond_arg of cond_thunk() return value
   RT_PD_COND_BIT1   = 3,  // Fast C: 1-bit src[cond_arg] !== 1'b0
   RT_PD_COND_BIT0   = 4,  // Fast C: 1-bit src[cond_arg] !== 1'b1 (~a or !a)
   RT_PD_COND_AND    = 5,  // Fast C: 2..6-literal 1-bit AND (cond_arg = count)
};

#define RT_PD_MAX_AND_LITS 6

// Immutable shared Shape binary blob layout (8-byte aligned, R1/R4/R5/R6):
//   rt_path_shape_hdr_t  hdr;
//   rt_path_shape_path_t paths[hdr.npaths];
//   rt_path_stamp_desc_t stamps[hdr.nstamps];
//   rt_path_bit_desc_t   bits[(hdr.flags & RT_PD_SHAPE_ALL_FULL) ? 1 : hdr.width];
//   rt_path_inst_t       insts[hdr.ninsts];
//   uint16_t             ifnone_peers[hdr.npeers];

typedef struct {
   uint32_t width;
   uint32_t npaths;
   uint32_t nsrcs;
   uint32_t nstamps;
   uint32_t ndsts;
   uint32_t ninsts;
   uint32_t npeers;
   uint32_t flags;
   uint32_t n_thunk_conds;
   uint8_t  kind;          // RT_PD_KIND_PORT or RT_PD_KIND_NET (R5)
   uint8_t  pad[3];
} rt_path_shape_hdr_t;

typedef struct {
   uint32_t vpath_idx;     // Stable V_PATH index in specify block (R4)
   uint32_t cond_kind;     // RT_PD_COND_*
   uint32_t cond_arg;      // THUNK: bit idx; BIT1/BIT0: src idx; AND: lit count
   uint32_t ifnone_lo;     // Start index in ifnone_peers[]
   uint32_t ifnone_cnt;    // Count of competing conditional paths
   uint16_t cond_srcs[RT_PD_MAX_AND_LITS]; // AND: source indices
   uint8_t  cond_invs[RT_PD_MAX_AND_LITS]; // AND: 1 if literal is inverted (~a/!a)
   uint8_t  pad[2];
} rt_path_shape_path_t;

typedef struct {
   uint32_t src_idx;
   uint8_t  posedge;       // 1 = posedge, 0 = negedge
   uint8_t  is_vhdl;       // 1 = VHDL std_logic encoding
   uint8_t  pad[2];
} rt_path_stamp_desc_t;

typedef struct {
   uint32_t start;
   uint32_t count;
} rt_path_bit_desc_t;

typedef struct {
   uint16_t path_idx;      // Index into shape->paths[]
   uint16_t src_idx;       // srcs[] index if !is_stamp, stamps[] index if is_stamp
   uint16_t dst_bit;       // Output bit index in V_PATH expansion (R4)
   uint16_t src_bit;       // Input bit index in V_PATH expansion (R4)
   uint8_t  is_stamp;
   uint8_t  pad[7];
} rt_path_inst_t;

// Per-instance Value Slice binary blob layout (8-byte aligned, R1/R2/R3/R6):
//   rt_path_vals_hdr_t  hdr;
//   rt_path_val_entry_t entries[hdr.nentries];
//   int64_t             val_pool[hdr.nvals];

typedef struct {
   uint32_t nentries;      // npaths (default) or ninsts (if RT_PD_VALS_PER_INST)
   uint32_t nvals;         // Total int64_t entries in val_pool[]
   uint32_t flags;         // RT_PD_VALS_*
   uint32_t pad;
   int64_t  uniform_d;     // Valid if RT_PD_VALS_ALL_SAME_DLY
   int64_t  uniform_r;     // Valid if RT_PD_VALS_UNIFORM_REJECT (-1 if none)
   int64_t  uniform_e;     // Error limit if uniform (-1 if none)
} rt_path_vals_hdr_t;

typedef struct {
   uint32_t val_off;       // Start index in val_pool[]
   uint8_t  vclass;        // RT_PD_CLASS_{1,2,3,6,12}
   uint8_t  has_zero;      // 1 if any transition delay == 0
   uint8_t  has_reject;    // 1 if reject >= 0
   uint8_t  has_error;     // 1 if error >= 0
   int64_t  reject;        // PATHPULSE$ reject limit in fs (-1 if none)
   int64_t  error;         // PATHPULSE$ error limit in fs (-1 if none)
} rt_path_val_entry_t;

// Compact design value blob (D3): packs per-stage value slices into one flat
// u32 pool (fs values <= UINT32_MAX, ~4.29 ms) with an i64 escape pool for
// larger values.  Each slice starts at u32_pool[val_off] with header word h0:
//   bits  0..5:  vals_flags (RT_PD_VALS_*)
//   bits  6..8:  vclass0 code (0=1, 1=2, 2=3, 3=6, 4=12)
//   bit   9:     single_entry (nentries == 1, or ALL_SAME_DLY)
//   bit  10:     e0_has_zero
//   bit  11:     e0_has_reject
//   bit  12:     e0_is_i64
//   bits 13..31: nentries (when !single_entry)
// For single_entry / ALL_SAME_DLY: values immediately follow at val_off + 1
// (or 1 u32 index into i64_pool if e0_is_i64), with optional reject after.
// For multi-entry: nentries 32-bit entry descriptors follow at val_off + 1:
//   bits  0..2:  vclass code (0..4)
//   bit   3:     has_zero
//   bit   4:     has_reject
//   bit   5:     is_i64
//   bits  6..31: rel_off (offset from val_off in u32_pool, or i64_pool index)
#define RT_PD_CV_FLAGS_MASK    0x3fu
#define RT_PD_CV_VCLASS_SHIFT  6u
#define RT_PD_CV_VCLASS_MASK   0x7u
#define RT_PD_CV_SINGLE        (1u << 9)
#define RT_PD_CV_E0_ZERO       (1u << 10)
#define RT_PD_CV_E0_REJECT     (1u << 11)
#define RT_PD_CV_E0_I64        (1u << 12)
#define RT_PD_CV_NENT_SHIFT    13u

#define RT_PD_CVE_VCLASS_MASK  0x7u
#define RT_PD_CVE_ZERO         (1u << 3)
#define RT_PD_CVE_REJECT       (1u << 4)
#define RT_PD_CVE_I64          (1u << 5)
#define RT_PD_CVE_OFF_SHIFT    6u

typedef struct {
   uint32_t *u32;
   uint32_t  u32_cnt;
   uint32_t  u32_cap;
   int64_t  *i64;
   uint32_t  i64_cnt;
   uint32_t  i64_cap;
} rt_pd_cval_pool_t;

static const int8_t pd_trans_lut[4][4] = {
   { -1,       RT_PD_01, RT_PD_0Z, RT_PD_0X },
   { RT_PD_10, -1,       RT_PD_1Z, RT_PD_1X },
   { RT_PD_Z0, RT_PD_Z1, -1,       RT_PD_ZX },
   { RT_PD_X0, RT_PD_X1, RT_PD_XZ, -1       },
};

static inline bool pd_match_edge(bool posedge, uint8_t old_v, uint8_t cur_v)
{
   if (posedge)
      return (old_v == 0 && cur_v != 0) || (cur_v == 1 && old_v != 1);
   else
      return (old_v == 1 && cur_v != 1) || (cur_v == 0 && old_v != 0);
}

static inline uint32_t pd_vclass_to_code(uint8_t vclass)
{
   switch (vclass) {
   case RT_PD_CLASS_1:  return 0u;
   case RT_PD_CLASS_2:  return 1u;
   case RT_PD_CLASS_3:  return 2u;
   case RT_PD_CLASS_6:  return 3u;
   case RT_PD_CLASS_12: return 4u;
   default: should_not_reach_here();
   }
}

static inline uint8_t pd_code_to_vclass(uint32_t code)
{
   static const uint8_t tab[5] = {
      RT_PD_CLASS_1, RT_PD_CLASS_2, RT_PD_CLASS_3,
      RT_PD_CLASS_6, RT_PD_CLASS_12,
   };
   return code < 5u ? tab[code] : RT_PD_CLASS_1;
}

static inline int64_t pd_val_delay_i64(uint8_t vclass, const int64_t *v, int tr)
{
   switch (vclass) {
   case RT_PD_CLASS_1:
      return v[0];
   case RT_PD_CLASS_2:
      switch (tr) {
      case RT_PD_01: case RT_PD_0Z: case RT_PD_Z1: case RT_PD_0X: case RT_PD_X1:
         return v[0];
      case RT_PD_10: case RT_PD_1Z: case RT_PD_Z0: case RT_PD_1X: case RT_PD_X0:
         return v[1];
      case RT_PD_XZ:
         return MAX(v[0], v[1]);
      case RT_PD_ZX:
         return MIN(v[0], v[1]);
      default:
         return v[0];
      }
   case RT_PD_CLASS_3:
      switch (tr) {
      case RT_PD_01: case RT_PD_Z1: case RT_PD_X1: return v[0];
      case RT_PD_10: case RT_PD_Z0: case RT_PD_X0: return v[1];
      case RT_PD_0Z: case RT_PD_1Z: case RT_PD_XZ: return v[2];
      case RT_PD_0X: return MIN(v[2], v[0]);
      case RT_PD_1X: return MIN(v[2], v[1]);
      case RT_PD_ZX: return MIN(v[0], v[1]);
      default: return v[0];
      }
   case RT_PD_CLASS_6:
      if (tr < RT_PD_0X)
         return v[tr];
      switch (tr) {
      case RT_PD_0X: return MIN(v[RT_PD_0Z], v[RT_PD_01]);
      case RT_PD_X1: return MAX(v[RT_PD_Z1], v[RT_PD_01]);
      case RT_PD_1X: return MIN(v[RT_PD_1Z], v[RT_PD_10]);
      case RT_PD_X0: return MAX(v[RT_PD_Z0], v[RT_PD_10]);
      case RT_PD_XZ: return MAX(v[RT_PD_1Z], v[RT_PD_0Z]);
      case RT_PD_ZX: return MIN(v[RT_PD_Z1], v[RT_PD_Z0]);
      default: return v[0];
      }
   case RT_PD_CLASS_12:
      return v[tr];
   default:
      should_not_reach_here();
   }
}

static inline int64_t pd_val_delay_u32(uint8_t vclass, const uint32_t *v, int tr)
{
   switch (vclass) {
   case RT_PD_CLASS_1:
      return (int64_t)v[0];
   case RT_PD_CLASS_2:
      switch (tr) {
      case RT_PD_01: case RT_PD_0Z: case RT_PD_Z1: case RT_PD_0X: case RT_PD_X1:
         return (int64_t)v[0];
      case RT_PD_10: case RT_PD_1Z: case RT_PD_Z0: case RT_PD_1X: case RT_PD_X0:
         return (int64_t)v[1];
      case RT_PD_XZ:
         return (int64_t)MAX(v[0], v[1]);
      case RT_PD_ZX:
         return (int64_t)MIN(v[0], v[1]);
      default:
         return (int64_t)v[0];
      }
   case RT_PD_CLASS_3:
      switch (tr) {
      case RT_PD_01: case RT_PD_Z1: case RT_PD_X1: return (int64_t)v[0];
      case RT_PD_10: case RT_PD_Z0: case RT_PD_X0: return (int64_t)v[1];
      case RT_PD_0Z: case RT_PD_1Z: case RT_PD_XZ: return (int64_t)v[2];
      case RT_PD_0X: return (int64_t)MIN(v[2], v[0]);
      case RT_PD_1X: return (int64_t)MIN(v[2], v[1]);
      case RT_PD_ZX: return (int64_t)MIN(v[0], v[1]);
      default: return (int64_t)v[0];
      }
   case RT_PD_CLASS_6:
      if (tr < RT_PD_0X)
         return (int64_t)v[tr];
      switch (tr) {
      case RT_PD_0X: return (int64_t)MIN(v[RT_PD_0Z], v[RT_PD_01]);
      case RT_PD_X1: return (int64_t)MAX(v[RT_PD_Z1], v[RT_PD_01]);
      case RT_PD_1X: return (int64_t)MIN(v[RT_PD_1Z], v[RT_PD_10]);
      case RT_PD_X0: return (int64_t)MAX(v[RT_PD_Z0], v[RT_PD_10]);
      case RT_PD_XZ: return (int64_t)MAX(v[RT_PD_1Z], v[RT_PD_0Z]);
      case RT_PD_ZX: return (int64_t)MIN(v[RT_PD_Z1], v[RT_PD_Z0]);
      default: return (int64_t)v[0];
      }
   case RT_PD_CLASS_12:
      return (int64_t)v[tr];
   default:
      should_not_reach_here();
   }
}

static inline int64_t pd_val_delay(const rt_path_val_entry_t *ve,
                                   const int64_t *pool, int tr)
{
   return pd_val_delay_i64(ve->vclass, pool + ve->val_off, tr);
}

static inline void pd_eval_ifnone(const rt_path_shape_hdr_t *shdr,
                                  const rt_path_shape_path_t *paths,
                                  const uint16_t *peers,
                                  uint8_t *enabled)
{
   if (!(shdr->flags & RT_PD_SHAPE_HAS_IFNONE))
      return;
   for (uint32_t i = 0; i < shdr->npaths; i++) {
      const rt_path_shape_path_t *p = &(paths[i]);
      if (p->cond_kind != RT_PD_COND_IFNONE || p->ifnone_cnt == 0)
         continue;
      uint8_t other = 0;
      for (uint32_t j = 0; j < p->ifnone_cnt; j++)
         other |= enabled[peers[p->ifnone_lo + j]];
      enabled[i] = !other;
   }
}

static inline uint32_t pd_cval_push_u32(rt_pd_cval_pool_t *p, uint32_t v)
{
   if (p->u32_cnt == p->u32_cap) {
      p->u32_cap = MAX(p->u32_cap * 2, 256u);
      p->u32 = xrealloc_array(p->u32, p->u32_cap, sizeof(uint32_t));
   }
   const uint32_t idx = p->u32_cnt++;
   p->u32[idx] = v;
   return idx;
}

static inline uint32_t pd_cval_push_i64(rt_pd_cval_pool_t *p, int64_t v)
{
   if (p->i64_cnt == p->i64_cap) {
      p->i64_cap = MAX(p->i64_cap * 2, 64u);
      p->i64 = xrealloc_array(p->i64, p->i64_cap, sizeof(int64_t));
   }
   const uint32_t idx = p->i64_cnt++;
   p->i64[idx] = v;
   return idx;
}

static inline bool pd_entry_fits_u32(const rt_path_val_entry_t *ve,
                                     const int64_t *vpool)
{
   const int64_t *v = vpool + ve->val_off;
   for (uint32_t k = 0; k < ve->vclass; k++) {
      if (v[k] < 0 || v[k] > (int64_t)UINT32_MAX)
         return false;
   }
   if (ve->has_reject && (ve->reject < 0 || ve->reject > (int64_t)UINT32_MAX))
      return false;
   return true;
}

static inline uint32_t pd_cval_pack(rt_pd_cval_pool_t *pool,
                                    const rt_path_vals_hdr_t *vhdr,
                                    const rt_path_val_entry_t *ventries,
                                    const int64_t *vpool)
{
   const uint32_t base = pool->u32_cnt;
   const uint32_t flags = vhdr->flags & RT_PD_CV_FLAGS_MASK;
   const uint32_t nent = vhdr->nentries;

   if (flags & RT_PD_VALS_ALL_ZERO) {
      pd_cval_push_u32(pool, flags | RT_PD_CV_SINGLE);
      return base;
   }

   if (flags & RT_PD_VALS_ALL_SAME_DLY) {
      const bool has_r = vhdr->uniform_r >= 0;
      const bool is_i64 = vhdr->uniform_d < 0
         || vhdr->uniform_d > (int64_t)UINT32_MAX
         || (has_r && vhdr->uniform_r > (int64_t)UINT32_MAX);
      uint32_t h0 = flags | RT_PD_CV_SINGLE
         | (has_r ? RT_PD_CV_E0_REJECT : 0u)
         | (is_i64 ? RT_PD_CV_E0_I64 : 0u)
         | (vhdr->uniform_d == 0 ? RT_PD_CV_E0_ZERO : 0u);
      pd_cval_push_u32(pool, h0);
      if (is_i64) {
         const uint32_t ioff = pd_cval_push_i64(pool, vhdr->uniform_d);
         if (has_r)
            pd_cval_push_i64(pool, vhdr->uniform_r);
         pd_cval_push_u32(pool, ioff);
      }
      else {
         pd_cval_push_u32(pool, (uint32_t)vhdr->uniform_d);
         if (has_r)
            pd_cval_push_u32(pool, (uint32_t)vhdr->uniform_r);
      }
      return base;
   }

   if (nent == 1) {
      const rt_path_val_entry_t *ve = &(ventries[0]);
      const bool fits = pd_entry_fits_u32(ve, vpool);
      const uint32_t vc = pd_vclass_to_code(ve->vclass);
      const uint32_t h0 = flags | RT_PD_CV_SINGLE
         | (vc << RT_PD_CV_VCLASS_SHIFT)
         | (ve->has_zero ? RT_PD_CV_E0_ZERO : 0u)
         | (ve->has_reject ? RT_PD_CV_E0_REJECT : 0u)
         | (!fits ? RT_PD_CV_E0_I64 : 0u);
      pd_cval_push_u32(pool, h0);
      const int64_t *v = vpool + ve->val_off;
      if (fits) {
         for (uint32_t k = 0; k < ve->vclass; k++)
            pd_cval_push_u32(pool, (uint32_t)v[k]);
         if (ve->has_reject)
            pd_cval_push_u32(pool, (uint32_t)ve->reject);
      }
      else {
         const uint32_t ioff = pool->i64_cnt;
         for (uint32_t k = 0; k < ve->vclass; k++)
            pd_cval_push_i64(pool, v[k]);
         if (ve->has_reject)
            pd_cval_push_i64(pool, ve->reject);
         pd_cval_push_u32(pool, ioff);
      }
      return base;
   }

   // Multi-entry slice
   const uint32_t h0 = flags | (nent << RT_PD_CV_NENT_SHIFT);
   pd_cval_push_u32(pool, h0);
   // Reserve nent descriptor words
   for (uint32_t i = 0; i < nent; i++)
      pd_cval_push_u32(pool, 0u);

   for (uint32_t i = 0; i < nent; i++) {
      const rt_path_val_entry_t *ve = &(ventries[i]);
      const bool fits = pd_entry_fits_u32(ve, vpool);
      const uint32_t vc = pd_vclass_to_code(ve->vclass);
      const int64_t *v = vpool + ve->val_off;
      uint32_t off;
      if (fits) {
         off = pool->u32_cnt - base;
         for (uint32_t k = 0; k < ve->vclass; k++)
            pd_cval_push_u32(pool, (uint32_t)v[k]);
         if (ve->has_reject)
            pd_cval_push_u32(pool, (uint32_t)ve->reject);
      }
      else {
         off = pool->i64_cnt;
         for (uint32_t k = 0; k < ve->vclass; k++)
            pd_cval_push_i64(pool, v[k]);
         if (ve->has_reject)
            pd_cval_push_i64(pool, ve->reject);
      }
      pool->u32[base + 1 + i] = vc
         | (ve->has_zero ? RT_PD_CVE_ZERO : 0u)
         | (ve->has_reject ? RT_PD_CVE_REJECT : 0u)
         | (!fits ? RT_PD_CVE_I64 : 0u)
         | (off << RT_PD_CVE_OFF_SHIFT);
   }
   return base;
}

static inline uint32_t pd_cval_copy_slice(rt_pd_cval_pool_t *dst,
                                          const rt_pd_cval_pool_t *src,
                                          uint32_t src_off)
{
   const uint32_t base = dst->u32_cnt;
   const uint32_t h0 = src->u32[src_off];

   if (h0 & RT_PD_VALS_ALL_ZERO) {
      pd_cval_push_u32(dst, h0);
      return base;
   }

   if (h0 & RT_PD_CV_SINGLE) {
      const uint8_t vc = pd_code_to_vclass((h0 >> RT_PD_CV_VCLASS_SHIFT)
                                           & RT_PD_CV_VCLASS_MASK);
      const uint32_t n = (uint32_t)vc + ((h0 & RT_PD_CV_E0_REJECT) ? 1u : 0u);
      pd_cval_push_u32(dst, h0);
      if (h0 & RT_PD_CV_E0_I64) {
         const uint32_t si = src->u32[src_off + 1];
         const uint32_t ioff = dst->i64_cnt;
         for (uint32_t k = 0; k < n; k++)
            pd_cval_push_i64(dst, src->i64[si + k]);
         pd_cval_push_u32(dst, ioff);
      }
      else {
         for (uint32_t k = 0; k < n; k++)
            pd_cval_push_u32(dst, src->u32[src_off + 1 + k]);
      }
      return base;
   }

   const uint32_t nent = h0 >> RT_PD_CV_NENT_SHIFT;
   pd_cval_push_u32(dst, h0);
   for (uint32_t i = 0; i < nent; i++)
      pd_cval_push_u32(dst, 0u);

   for (uint32_t i = 0; i < nent; i++) {
      const uint32_t ed = src->u32[src_off + 1 + i];
      const uint8_t vc = pd_code_to_vclass(ed & RT_PD_CVE_VCLASS_MASK);
      const uint32_t n = (uint32_t)vc + ((ed & RT_PD_CVE_REJECT) ? 1u : 0u);
      const uint32_t soff = ed >> RT_PD_CVE_OFF_SHIFT;
      uint32_t doff;
      if (ed & RT_PD_CVE_I64) {
         doff = dst->i64_cnt;
         for (uint32_t k = 0; k < n; k++)
            pd_cval_push_i64(dst, src->i64[soff + k]);
      }
      else {
         doff = dst->u32_cnt - base;
         for (uint32_t k = 0; k < n; k++)
            pd_cval_push_u32(dst, src->u32[src_off + soff + k]);
      }
      dst->u32[base + 1 + i] = (ed & 0x3fu) | (doff << RT_PD_CVE_OFF_SHIFT);
   }
   return base;
}

static inline void pd_cval_entry_get(const rt_pd_cval_pool_t *pool,
                                     uint32_t val_off, uint32_t vidx, int tr,
                                     int64_t *d_out, int64_t *r_out)
{
   const uint32_t *u = pool->u32 + val_off;
   const uint32_t h0 = u[0];
   if (h0 & RT_PD_VALS_ALL_ZERO) {
      *d_out = 0;
      *r_out = 0;
      return;
   }
   if (h0 & RT_PD_CV_SINGLE) {
      const uint8_t vc = pd_code_to_vclass((h0 >> RT_PD_CV_VCLASS_SHIFT)
                                           & RT_PD_CV_VCLASS_MASK);
      const bool has_r = !!(h0 & RT_PD_CV_E0_REJECT);
      int64_t d, r;
      if (unlikely(h0 & RT_PD_CV_E0_I64)) {
         const int64_t *iv = pool->i64 + u[1];
         d = pd_val_delay_i64(vc, iv, tr);
         r = (has_r && iv[vc] < d) ? iv[vc] : d;
      }
      else {
         const uint32_t *uv = u + 1;
         d = pd_val_delay_u32(vc, uv, tr);
         r = (has_r && (int64_t)uv[vc] < d) ? (int64_t)uv[vc] : d;
      }
      *d_out = d;
      *r_out = r;
      return;
   }

   const uint32_t ed = u[1 + vidx];
   const uint8_t vc = pd_code_to_vclass(ed & RT_PD_CVE_VCLASS_MASK);
   const bool has_r = !!(ed & RT_PD_CVE_REJECT);
   const uint32_t off = ed >> RT_PD_CVE_OFF_SHIFT;
   int64_t d, r;
   if (unlikely(ed & RT_PD_CVE_I64)) {
      const int64_t *iv = pool->i64 + off;
      d = pd_val_delay_i64(vc, iv, tr);
      r = (has_r && iv[vc] < d) ? iv[vc] : d;
   }
   else {
      const uint32_t *uv = u + off;
      d = pd_val_delay_u32(vc, uv, tr);
      r = (has_r && (int64_t)uv[vc] < d) ? (int64_t)uv[vc] : d;
   }
   *d_out = d;
   *r_out = r;
}

static inline bool pd_cval_entry_has_zero(const rt_pd_cval_pool_t *pool,
                                          uint32_t val_off, uint32_t vidx)
{
   const uint32_t *u = pool->u32 + val_off;
   const uint32_t h0 = u[0];
   if (h0 & RT_PD_CV_SINGLE)
      return !!(h0 & RT_PD_CV_E0_ZERO);
   return !!(u[1 + vidx] & RT_PD_CVE_ZERO);
}

// Unified delay selection shared by kernel stages (compact=false) and
// svsim hosted stages (compact=true): one implementation, two value decoders.
static inline void pd_select_delay_impl(const rt_path_shape_hdr_t *shdr,
                                        const rt_path_inst_t *all_insts,
                                        const rt_path_bit_desc_t *bd,
                                        bool compact,
                                        const rt_path_vals_hdr_t *vhdr,
                                        const rt_path_val_entry_t *ventries,
                                        const int64_t *vpool,
                                        const rt_pd_cval_pool_t *cpool,
                                        uint32_t val_off,
                                        const uint8_t *enabled,
                                        const int64_t *src_ages,
                                        const int64_t *stamp_ages,
                                        int tr, uint64_t now,
                                        int64_t *after_out,
                                        int64_t *reject_out)
{
   const uint32_t vflags = compact
      ? (cpool->u32[val_off] & RT_PD_CV_FLAGS_MASK) : vhdr->flags;

   if (bd->count == 0 || (vflags & RT_PD_VALS_ALL_ZERO)) {
      *after_out = 0;
      *reject_out = 0;
      return;
   }

   const rt_path_inst_t *insts = all_insts + bd->start;
   const uint32_t ninst = bd->count;

   // NET stage kind (R5): single direct delay from source == port_sig (age == 0)
   if (shdr->kind == RT_PD_KIND_NET) {
      const uint32_t vidx = (vflags & RT_PD_VALS_PER_INST)
         ? bd->start : insts[0].path_idx;
      int64_t d, r;
      if (compact)
         pd_cval_entry_get(cpool, val_off, vidx, tr, &d, &r);
      else {
         const rt_path_val_entry_t *ve = &(ventries[vidx]);
         d = pd_val_delay(ve, vpool, tr);
         r = (ve->has_reject && ve->reject < d) ? ve->reject : d;
      }
      *after_out = d;
      *reject_out = r;
      return;
   }

   // Fast path: all entries share identical delay & reject
   if (vflags & RT_PD_VALS_ALL_SAME_DLY) {
      int64_t tmin = INT64_MAX;
      bool anyen = false;
      for (uint32_t i = 0; i < ninst; i++) {
         if (enabled != NULL && !enabled[insts[i].path_idx])
            continue;
         anyen = true;
         const int64_t a = insts[i].is_stamp
            ? stamp_ages[insts[i].src_idx] : src_ages[insts[i].src_idx];
         if (a < tmin) {
            tmin = a;
            if (tmin == 0)
               break;
         }
      }
      if (!anyen) {
         *after_out = 0;
         *reject_out = 0;
         return;
      }
      const int64_t spent = (tmin == INT64_MAX) ? (int64_t)now : tmin;
      int64_t d, r;
      if (compact)
         pd_cval_entry_get(cpool, val_off, 0, 0, &d, &r);
      else {
         d = vhdr->uniform_d;
         r = (vhdr->uniform_r >= 0 && vhdr->uniform_r < d)
            ? vhdr->uniform_r : d;
      }
      const int64_t after = (d > spent) ? (d - spent) : 0;
      if (after < r)
         r = after;
      *after_out = after;
      *reject_out = r;
      return;
   }

   int64_t tmin = INT64_MAX;
   bool anyen = false;
   const bool check_zero = !!(vflags & RT_PD_VALS_HAS_ZERO_DLY);
   const bool per_inst = !!(vflags & RT_PD_VALS_PER_INST);

   for (uint32_t i = 0; i < ninst; i++) {
      const uint16_t pi = insts[i].path_idx;
      if (enabled != NULL && !enabled[pi])
         continue;
      anyen = true;
      const int64_t a = insts[i].is_stamp
         ? stamp_ages[insts[i].src_idx] : src_ages[insts[i].src_idx];
      if (a == 0 && check_zero) {
         const uint32_t vidx = per_inst ? (bd->start + i) : pi;
         const bool hz = compact
            ? pd_cval_entry_has_zero(cpool, val_off, vidx)
            : (ventries[vidx].has_zero != 0);
         if (hz) {
            int64_t d, r;
            if (compact)
               pd_cval_entry_get(cpool, val_off, vidx, tr, &d, &r);
            else
               d = pd_val_delay(&(ventries[vidx]), vpool, tr);
            if (d == 0) {
               // Active zero-delay path wins 30.5.3 tie-breaking immediately
               *after_out = 0;
               *reject_out = 0;
               return;
            }
         }
      }
      if (a < tmin)
         tmin = a;
   }

   if (!anyen) {
      *after_out = 0;
      *reject_out = 0;
      return;
   }

   int64_t best_d = INT64_MAX, best_r = 0;
   for (uint32_t i = 0; i < ninst; i++) {
      const uint16_t pi = insts[i].path_idx;
      if (enabled != NULL && !enabled[pi])
         continue;
      const int64_t a = insts[i].is_stamp
         ? stamp_ages[insts[i].src_idx] : src_ages[insts[i].src_idx];
      if (a != tmin)
         continue;
      const uint32_t vidx = per_inst ? (bd->start + i) : pi;
      int64_t d, r;
      if (compact)
         pd_cval_entry_get(cpool, val_off, vidx, tr, &d, &r);
      else {
         const rt_path_val_entry_t *ve = &(ventries[vidx]);
         d = pd_val_delay(ve, vpool, tr);
         r = (ve->has_reject && ve->reject < d) ? ve->reject : d;
      }
      if (d < best_d) {
         best_d = d;
         best_r = r;
      }
   }

   const int64_t spent = (tmin == INT64_MAX) ? (int64_t)now : tmin;
   const int64_t after = (best_d > spent) ? (best_d - spent) : 0;
   const int64_t reject = (best_r < after) ? best_r : after;
   *after_out = after;
   *reject_out = reject;
}

typedef struct {
   const rt_path_shape_hdr_t  *shdr;
   const rt_path_shape_path_t *paths;
   const rt_path_stamp_desc_t *stamps_desc;
   const rt_path_bit_desc_t   *bits;
   const rt_path_inst_t       *insts;
   const uint16_t             *peers;
   const rt_path_vals_hdr_t   *vhdr;
   const rt_path_val_entry_t  *ventries;
   const int64_t              *vpool;
   const rt_pd_cval_pool_t    *cval_pool;
   uint32_t                    cval_off;
   rt_signal_t                *port_sig;
   uint32_t                    port_offset;
   rt_signal_t                *dst_sig;
   uint32_t                    dst_offset;
   uint32_t                    dst_count;
   bool                        dst_sole_driver;
   bool                        dst_has_kproc;
   bool                        has_error_ne_reject;
   bool                        has_uid;
} rt_path_stage_info_t;

void *x_path_stage_new(const void *shape, size_t shape_size,
                       const void *vals, size_t vals_size,
                       sig_shared_t *port_sig, uint32_t port_offset);
void x_path_stage_add_src(void *stage, uint32_t idx, sig_shared_t *sig,
                          uint32_t offset, uint32_t count);
void x_path_stage_add_dst(void *stage, uint32_t idx, sig_shared_t *sig,
                          uint32_t offset, uint32_t count);
void x_path_stage_set_cond(void *stage, void *closure);
void x_path_stage_set_uid(void *stage, uint32_t uid);
void x_path_stage_finish(void *stage);
void x_sdf_apply_patches(const void *blob, size_t size);

#endif  // _RT_PATHSTAGE_H
