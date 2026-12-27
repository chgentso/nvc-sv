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
#include "access.h"
#include "array.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit.h"
#include "jit/jit-priv.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "svcore/core-ir.h"
#include "svcore/core-rt.h"
#include "thread.h"
#include "tree.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __GLIBC__
#include <malloc.h>
#endif

typedef struct {
   uint32_t     width;
   uint32_t     nwords;
   mir_value_t *a;       // [nwords] of t_u64 (top word masked to width)
   mir_value_t *b;       // [nwords] of t_u64 (NULL in 2s mode)
   mir_value_t  is_x;    // t_bool in 2s mode (MIR_NULL_VALUE if guaranteed 2s)
   bool         is_2s;   // Statically guaranteed B-plane == 0
} eval_t;

typedef struct {
   mir_value_t *buf;
   size_t       used;
   size_t       cap;
} mv_pool_t;

typedef struct _shape_dedup shape_dedup_t;
typedef struct _commit_pool commit_pool_t;

typedef struct {
   const core_region_t *r;
   const core_sched_t  *s;
   mir_context_t       *mc;

   // Generation-stamped caches reused across all units in a region
   eval_t              *vcache;
   uint32_t            *vgen;
   eval_t              *ncache;
   uint32_t            *ngen;
   uint32_t             cur_gen;

   // Current MIR unit state
   mir_unit_t          *mu;
   bool                 is_4s;
   bool                 track_changed;
   int32_t              cur_part_id;   // >= 0 when inside a comb/SCC partition
   bool                 defer_stores;  // True inside SCC _2s before bail check

   mir_type_t           t_offset;
   mir_type_t           t_bool;
   mir_type_t           t_u8;
   mir_type_t           t_u16;
   mir_type_t           t_u32;
   mir_type_t           t_word;
   mir_type_t           t_u64;
   mir_type_t           t_s64;
   mir_type_t           t_u64p;
   mir_type_t           t_u64pp;

   mir_value_t          p_state_a;
   mir_value_t          p_state_b;
   mir_value_t          p_next_a;
   mir_value_t          p_next_b;
   mir_value_t          p_mem_a;
   mir_value_t          p_mem_b;
   mir_value_t          p_mem_clean;
   mir_value_t          p_wdirty_bmap;
   mir_value_t          p_wdirty_list;
   mir_value_t          p_smap;
   const uint32_t      *cur_guarded_slots;
   uint32_t             cur_guarded_count;

   mir_value_t          c_zero;
   mir_value_t          c_one;
   mir_value_t          c_all1;
   mir_value_t          c_false;
   mir_value_t          c_true;

   mir_block_t          entry_bb;
   mir_block_t          bail_block;
   mir_value_t          any_out_b;     // Accumulated OR of written b words (_4s)
   mir_value_t          any_chg;       // Accumulated XOR of old vs new written words
   mir_value_t          any_b_chg;     // Accumulated (~old_b & new_b) (_4s 0->1 X-taint)
   uint32_t             n_chg_groups;  // 0 = scalar any_chg, 1..32 = per-group mask
   mir_value_t          chg_grp[CORE_MAX_CHG_GROUPS];

   // Census of shareable units (NVC_SV_CORE_CENSUS) and runtime shape-sharing
   bool                 census;
   bool                 norm;
   bool                 use_smap;
   bool                 wave_dirty;
   bool                 unit_wdirty;
   uint8_t             *slot_is_pub;
   uint8_t              cur_kind;
   uint64_t            *rank_key;
   uint32_t            *rank_val;
   uint32_t             rank_cap;
   uint32_t             rank_n;
   uint32_t             in_branch_depth;
   A(uint32_t)          smap_vals;
   A(mir_value_t)       smap_off_val;
   A(mir_block_t)       smap_off_bb;
   A(uint8_t)           smap_off_dom;
   ident_t             *cur_sym_out;
   core_u32_list_t     *cur_smap_out;
   shape_dedup_t       *dedup;
   commit_pool_t       *cpool;
   unsigned             units_remaining;
   uint32_t             shared_units;
   uint32_t             emitted_units;

   // Pool of mir_value_t slices allocated during one unit
   mv_pool_t           *pools;
   size_t               npools;
   size_t               cap_pools;
} emit_ctx_t;

static inline uint64_t width_mask64(uint32_t w)
{
   return w >= 64 ? UINT64_MAX : (w == 0 ? 0 : ((UINT64_C(1) << w) - 1));
}

static inline uint64_t word_mask(uint32_t width, uint32_t widx)
{
   const uint32_t nw = core_nwords(width);
   if (widx + 1u < nw)
      return UINT64_MAX;
   const uint32_t rem = width & 63u;
   return rem == 0 ? UINT64_MAX : width_mask64(rem);
}

static bool core_stats_enabled(void)
{
   const char *env = getenv("NVC_SV_CORE_STATS");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      return true;
   env = getenv("NVC_SV_CORE_DUMP");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      return true;
   return opt_get_int(OPT_ELAB_STATS) || opt_get_int(OPT_RT_STATS)
      || opt_get_int(OPT_VERBOSE);
}

static mir_value_t *pool_alloc(emit_ctx_t *ec, size_t n)
{
   if (n == 0)
      n = 1;
   if (ec->npools > 0) {
      mv_pool_t *p = &(ec->pools[ec->npools - 1]);
      if (p->used + n <= p->cap) {
         mir_value_t *ret = p->buf + p->used;
         p->used += n;
         return ret;
      }
   }
   const size_t new_cap = MAX((size_t)4096, n * 2);
   if (ec->npools == ec->cap_pools) {
      ec->cap_pools = ec->cap_pools ? ec->cap_pools * 2 : 8;
      ec->pools = xrealloc_array(ec->pools, ec->cap_pools, sizeof(mv_pool_t));
   }
   mv_pool_t *p = &(ec->pools[ec->npools++]);
   p->buf = xmalloc_array(new_cap, sizeof(mir_value_t));
   p->used = n;
   p->cap = new_cap;
   return p->buf;
}

static void pool_reset(emit_ctx_t *ec)
{
   for (size_t i = 0; i < ec->npools; i++)
      free(ec->pools[i].buf);
   free(ec->pools);
   ec->pools = NULL;
   ec->npools = 0;
   ec->cap_pools = 0;
}

static eval_t alloc_eval(emit_ctx_t *ec, uint32_t width)
{
   const uint32_t nw = core_nwords(width);
   eval_t ev = {
      .width  = width > 0 ? width : 1,
      .nwords = nw,
      .a      = pool_alloc(ec, nw),
      .b      = ec->is_4s ? pool_alloc(ec, nw) : NULL,
      .is_x   = MIR_NULL_VALUE,
   };
   return ev;
}

////////////////////////////////////////////////////////////////////////////////
// Scalar 64-bit MIR Helpers (on t_u64 = MIR_TYPE_VEC2(64, false))

static inline mir_value_t u64_const(emit_ctx_t *ec, uint64_t val)
{
   if (val == 0)          return ec->c_zero;
   if (val == 1)          return ec->c_one;
   if (val == UINT64_MAX) return ec->c_all1;
   return mir_const_vec(ec->mu, ec->t_u64, val, 0);
}

static inline mir_value_t u64_and(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, ec->c_zero) || mir_equals(r, ec->c_zero)) return ec->c_zero;
   if (mir_equals(l, ec->c_all1)) return r;
   if (mir_equals(r, ec->c_all1)) return l;
   if (mir_equals(l, r))          return l;
   return mir_build_binary(ec->mu, MIR_VEC_BIT_AND, ec->t_u64, l, r);
}

static inline mir_value_t u64_or(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, ec->c_zero)) return r;
   if (mir_equals(r, ec->c_zero)) return l;
   if (mir_equals(l, ec->c_all1) || mir_equals(r, ec->c_all1)) return ec->c_all1;
   if (mir_equals(l, r))          return l;
   return mir_build_binary(ec->mu, MIR_VEC_BIT_OR, ec->t_u64, l, r);
}

static inline mir_value_t u64_xor(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, ec->c_zero)) return r;
   if (mir_equals(r, ec->c_zero)) return l;
   if (mir_equals(l, r))          return ec->c_zero;
   return mir_build_binary(ec->mu, MIR_VEC_BIT_XOR, ec->t_u64, l, r);
}

static inline mir_value_t u64_not(emit_ctx_t *ec, mir_value_t x)
{
   if (mir_equals(x, ec->c_zero)) return ec->c_all1;
   if (mir_equals(x, ec->c_all1)) return ec->c_zero;
   return mir_build_unary(ec->mu, MIR_VEC_BIT_NOT, ec->t_u64, x);
}

static inline mir_value_t u64_add(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, ec->c_zero)) return r;
   if (mir_equals(r, ec->c_zero)) return l;
   return mir_build_binary(ec->mu, MIR_VEC_ADD, ec->t_u64, l, r);
}

static inline mir_value_t u64_sub(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(r, ec->c_zero)) return l;
   return mir_build_binary(ec->mu, MIR_VEC_SUB, ec->t_u64, l, r);
}

static inline mir_value_t u64_mul(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, ec->c_zero) || mir_equals(r, ec->c_zero)) return ec->c_zero;
   if (mir_equals(l, ec->c_one))  return r;
   if (mir_equals(r, ec->c_one))  return l;
   return mir_build_binary(ec->mu, MIR_VEC_MUL, ec->t_u64, l, r);
}

static inline mir_value_t u64_shl(emit_ctx_t *ec, mir_value_t l, mir_value_t sh)
{
   if (mir_equals(l, ec->c_zero) || mir_equals(sh, ec->c_zero)) return l;
   return mir_build_binary(ec->mu, MIR_VEC_SLL, ec->t_u64, l, sh);
}

static inline mir_value_t u64_shr(emit_ctx_t *ec, mir_value_t l, mir_value_t sh)
{
   if (mir_equals(l, ec->c_zero) || mir_equals(sh, ec->c_zero)) return l;
   return mir_build_binary(ec->mu, MIR_VEC_SRL, ec->t_u64, l, sh);
}

static inline mir_value_t u64_sra(emit_ctx_t *ec, mir_value_t l, mir_value_t sh)
{
   if (mir_equals(sh, ec->c_zero)) return l;
   mir_value_t sl = mir_build_cast(ec->mu, ec->t_s64, l);
   mir_value_t ssh = mir_build_cast(ec->mu, ec->t_s64, sh);
   mir_value_t res = mir_build_binary(ec->mu, MIR_VEC_SRA, ec->t_s64, sl, ssh);
   return mir_build_cast(ec->mu, ec->t_u64, res);
}

static inline mir_value_t u64_mask(emit_ctx_t *ec, mir_value_t x, uint64_t m)
{
   if (m == UINT64_MAX) return x;
   if (m == 0)          return ec->c_zero;
   return u64_and(ec, x, u64_const(ec, m));
}

static inline mir_value_t u64_nz(emit_ctx_t *ec, mir_value_t x)
{
   if (mir_equals(x, ec->c_zero)) return ec->c_false;
   if (mir_equals(x, ec->c_one) || mir_equals(x, ec->c_all1)) return ec->c_true;
   return mir_build_test(ec->mu, x);
}

static inline mir_value_t u64_eq(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, r)) return ec->c_true;
   return mir_build_test(ec->mu,
                         mir_build_binary(ec->mu, MIR_VEC_LOG_EQ, ec->t_u64, l, r));
}

static inline mir_value_t u64_ult(emit_ctx_t *ec, mir_value_t l, mir_value_t r)
{
   if (mir_equals(l, r)) return ec->c_false;
   return mir_build_test(ec->mu,
                         mir_build_binary(ec->mu, MIR_VEC_LT, ec->t_u64, l, r));
}

static inline mir_value_t u64_sel(emit_ctx_t *ec, mir_value_t cond,
                                  mir_value_t t, mir_value_t f)
{
   if (mir_equals(cond, ec->c_true))  return t;
   if (mir_equals(cond, ec->c_false)) return f;
   if (mir_equals(t, f))              return t;
   return mir_build_select(ec->mu, ec->t_u64, cond, t, f);
}

static inline mir_value_t bool_to_u64(emit_ctx_t *ec, mir_value_t b)
{
   if (mir_equals(b, ec->c_true))  return ec->c_one;
   if (mir_equals(b, ec->c_false)) return ec->c_zero;
   return mir_build_select(ec->mu, ec->t_u64, b, ec->c_one, ec->c_zero);
}

static inline mir_value_t b_not(emit_ctx_t *ec, mir_value_t x)
{
   if (mir_equals(x, ec->c_true))  return ec->c_false;
   if (mir_equals(x, ec->c_false)) return ec->c_true;
   return mir_build_not(ec->mu, x);
}

static inline mir_value_t b_and(emit_ctx_t *ec, mir_value_t a, mir_value_t b)
{
   if (mir_equals(a, ec->c_false) || mir_equals(b, ec->c_false)) return ec->c_false;
   if (mir_equals(a, ec->c_true)) return b;
   if (mir_equals(b, ec->c_true)) return a;
   if (mir_equals(a, b))          return a;
   return mir_build_and(ec->mu, a, b);
}

static inline mir_value_t b_or(emit_ctx_t *ec, mir_value_t a, mir_value_t b)
{
   if (mir_equals(a, ec->c_true) || mir_equals(b, ec->c_true)) return ec->c_true;
   if (mir_equals(a, ec->c_false)) return b;
   if (mir_equals(b, ec->c_false)) return a;
   if (mir_equals(a, b))           return a;
   return mir_build_or(ec->mu, a, b);
}

static inline mir_value_t u64_sext_from(emit_ctx_t *ec, mir_value_t x, uint32_t w)
{
   if (w == 0 || w >= 64)
      return x;
   const uint32_t sh = 64u - w;
   mir_value_t sv = u64_const(ec, sh);
   return u64_sra(ec, u64_shl(ec, x, sv), sv);
}

static inline mir_value_t or_bool(emit_ctx_t *ec, mir_value_t a, mir_value_t b)
{
   if (mir_is_null(a)) return b;
   if (mir_is_null(b)) return a;
   return mir_build_or(ec->mu, a, b);
}

static uint32_t census_rank(emit_ctx_t *ec, mir_value_t base, uint32_t off)
{
   if (ec->rank_n * 2 >= ec->rank_cap) {
      const uint32_t ncap = MAX(1024u, ec->rank_cap * 2);
      uint64_t *nk = xcalloc_array(ncap, sizeof(uint64_t));
      uint32_t *nv = xcalloc_array(ncap, sizeof(uint32_t));
      for (uint32_t i = 0; i < ec->rank_cap; i++) {
         if (ec->rank_val[i] == 0)
            continue;
         uint32_t h = (uint32_t)(ec->rank_key[i] * UINT64_C(0x9e3779b97f4a7c15) >> 40)
            & (ncap - 1);
         while (nv[h] != 0)
            h = (h + 1) & (ncap - 1);
         nk[h] = ec->rank_key[i];
         nv[h] = ec->rank_val[i];
      }
      free(ec->rank_key);
      free(ec->rank_val);
      ec->rank_key = nk;
      ec->rank_val = nv;
      ec->rank_cap = ncap;
   }

   const uint64_t key = ((uint64_t)base.bits << 32) | off;
   uint32_t h = (uint32_t)(key * UINT64_C(0x9e3779b97f4a7c15) >> 40)
      & (ec->rank_cap - 1);
   while (ec->rank_val[h] != 0) {
      if (ec->rank_key[h] == key)
         return ec->rank_val[h];
      h = (h + 1) & (ec->rank_cap - 1);
   }
   ec->rank_key[h] = key;
   ec->rank_val[h] = ++ec->rank_n;
   return ec->rank_n;
}

static uint32_t smap_rank(emit_ctx_t *ec, mir_value_t base, uint32_t off)
{
   if (ec->rank_n * 2 >= ec->rank_cap) {
      const uint32_t ncap = MAX(1024u, ec->rank_cap * 2);
      uint64_t *nk = xcalloc_array(ncap, sizeof(uint64_t));
      uint32_t *nv = xcalloc_array(ncap, sizeof(uint32_t));
      for (uint32_t i = 0; i < ec->rank_cap; i++) {
         if (ec->rank_val[i] == 0)
            continue;
         uint32_t h = (uint32_t)(ec->rank_key[i] * UINT64_C(0x9e3779b97f4a7c15) >> 40)
            & (ncap - 1);
         while (nv[h] != 0)
            h = (h + 1) & (ncap - 1);
         nk[h] = ec->rank_key[i];
         nv[h] = ec->rank_val[i];
      }
      free(ec->rank_key);
      free(ec->rank_val);
      ec->rank_key = nk;
      ec->rank_val = nv;
      ec->rank_cap = ncap;
   }

   uint32_t bk = 0;
   if (mir_equals(base, ec->p_next_a) || mir_equals(base, ec->p_next_b))
      bk = 1;
   else if (mir_equals(base, ec->p_mem_a) || mir_equals(base, ec->p_mem_b)
            || (!mir_is_null(ec->p_mem_clean) && mir_equals(base, ec->p_mem_clean)))
      bk = 2;

   const uint64_t key = ((uint64_t)bk << 32) | off;
   uint32_t h = (uint32_t)(key * UINT64_C(0x9e3779b97f4a7c15) >> 40)
      & (ec->rank_cap - 1);
   while (ec->rank_val[h] != 0) {
      if (ec->rank_key[h] == key)
         return ec->rank_val[h] - 1u;
      h = (h + 1) & (ec->rank_cap - 1);
   }
   const uint32_t r = ec->rank_n++;
   ec->rank_key[h] = key;
   ec->rank_val[h] = r + 1u;
   APUSH(ec->smap_vals, off);
   APUSH(ec->smap_off_val, MIR_NULL_VALUE);
   APUSH(ec->smap_off_bb, MIR_NULL_BLOCK);
   APUSH(ec->smap_off_dom, 0);
   return r;
}

static inline mir_value_t ptr_at(emit_ctx_t *ec, mir_value_t base, uint32_t off)
{
   if (unlikely(ec->norm)) {
      off = census_rank(ec, base, off);
      return mir_build_array_ref(ec->mu, base, mir_const(ec->mu, ec->t_offset, off));
   }
   if (unlikely(ec->use_smap)) {
      const uint32_t r = smap_rank(ec, base, off);
      unsigned pos;
      const mir_block_t cur_bb = mir_get_cursor(ec->mu, &pos);
      const mir_block_t prev_bb = ec->smap_off_bb.items[r];
      mir_value_t idx_off;
      if (!mir_is_null(ec->smap_off_val.items[r])
          && (ec->smap_off_dom.items[r] != 0 || mir_equals(prev_bb, cur_bb))) {
         idx_off = ec->smap_off_val.items[r];
      }
      else {
         mir_value_t sp = (r == 0)
            ? ec->p_smap
            : mir_build_array_ref(ec->mu, ec->p_smap, mir_const(ec->mu, ec->t_offset, r));
         mir_value_t idx_u32 = mir_build_load(ec->mu, sp);
         idx_off = mir_build_cast(ec->mu, ec->t_offset, idx_u32);
         if (ec->in_branch_depth == 0) {
            ec->smap_off_val.items[r] = idx_off;
            ec->smap_off_bb.items[r] = cur_bb;
            ec->smap_off_dom.items[r] = 1;
         }
         else if (mir_is_null(ec->smap_off_val.items[r])) {
            ec->smap_off_val.items[r] = idx_off;
            ec->smap_off_bb.items[r] = cur_bb;
            ec->smap_off_dom.items[r] = 0;
         }
      }
      return mir_build_array_ref(ec->mu, base, idx_off);
   }
   if (off == 0)
      return base;
   return mir_build_array_ref(ec->mu, base, mir_const(ec->mu, ec->t_offset, off));
}

static inline mir_value_t load_word(emit_ctx_t *ec, mir_value_t base, uint32_t off)
{
   return mir_build_load(ec->mu, ptr_at(ec, base, off));
}

static inline void store_word(emit_ctx_t *ec, mir_value_t base, uint32_t off,
                              mir_value_t val)
{
   mir_build_store(ec->mu, ptr_at(ec, base, off), val);
}

static void emit_bail_if(emit_ctx_t *ec, mir_value_t cond)
{
   assert(!ec->is_4s);
   if (mir_is_null(cond))
      return;
   int64_t cv;
   if (mir_get_const(ec->mu, cond, &cv)) {
      if (cv == 0)
         return;
   }
   if (mir_is_null(ec->bail_block))
      ec->bail_block = mir_add_block(ec->mu);

   mir_block_t b_cont = mir_add_block(ec->mu);
   mir_build_cond(ec->mu, cond, ec->bail_block, b_cont);
   mir_set_cursor(ec->mu, b_cont, MIR_APPEND);
}

static mir_value_t eval_or_a(emit_ctx_t *ec, const eval_t *ev)
{
   mir_value_t acc = ev->a[0];
   for (uint32_t i = 1; i < ev->nwords; i++)
      acc = u64_or(ec, acc, ev->a[i]);
   return acc;
}

static mir_value_t eval_or_b(emit_ctx_t *ec, const eval_t *ev)
{
   if (!ec->is_4s)
      return ec->c_zero;
   mir_value_t acc = ev->b[0];
   for (uint32_t i = 1; i < ev->nwords; i++)
      acc = u64_or(ec, acc, ev->b[i]);
   return acc;
}

// Definite-true condition: any bit is known 1 ((a & ~b) != 0)
static mir_value_t eval_is_def1(emit_ctx_t *ec, const eval_t *ev)
{
   if (!ec->is_4s)
      return u64_nz(ec, eval_or_a(ec, ev));
   mir_value_t acc = u64_and(ec, ev->a[0], u64_not(ec, ev->b[0]));
   for (uint32_t i = 1; i < ev->nwords; i++)
      acc = u64_or(ec, acc, u64_and(ec, ev->a[i], u64_not(ec, ev->b[i])));
   return u64_nz(ec, acc);
}

// Definite-false condition: all bits are known 0 ((a | b) == 0)
static mir_value_t eval_is_def0(emit_ctx_t *ec, const eval_t *ev)
{
   if (!ec->is_4s)
      return b_not(ec, u64_nz(ec, eval_or_a(ec, ev)));
   mir_value_t acc = u64_or(ec, ev->a[0], ev->b[0]);
   for (uint32_t i = 1; i < ev->nwords; i++)
      acc = u64_or(ec, acc, u64_or(ec, ev->a[i], ev->b[i]));
   return b_not(ec, u64_nz(ec, acc));
}

static eval_t coerce_eval_to_2s(emit_ctx_t *ec, const eval_t *ev)
{
   if (!ec->is_4s || ev->is_2s)
      return *ev;
   eval_t res = alloc_eval(ec, ev->width);
   res.is_2s = true;
   res.is_x = MIR_NULL_VALUE;
   for (uint32_t w = 0; w < ev->nwords; w++) {
      res.a[w] = u64_and(ec, ev->a[w], u64_not(ec, ev->b[w]));
      res.b[w] = ec->c_zero;
   }
   return res;
}

static inline bool wdirty_slot_wanted(const emit_ctx_t *ec, uint32_t off)
{
   if (!ec->unit_wdirty)
      return false;
   if (ec->use_smap)
      return true;
   return ec->slot_is_pub != NULL && off < ec->s->n_state_words
      && ec->slot_is_pub[off] != 0;
}

static void emit_wdirty_mark(emit_ctx_t *ec, uint32_t off, mir_value_t diff)
{
   if (!wdirty_slot_wanted(ec, off) || mir_is_null(diff))
      return;
   int64_t cv;
   if (mir_get_const(ec->mu, diff, &cv) && cv == 0)
      return;

   mir_unit_t *mu = ec->mu;
   mir_value_t slot_idx;
   mir_value_t bm_idx;
   mir_value_t bm_bit;
   mir_value_t slot_u32;

   if (ec->use_smap) {
      const uint32_t r = smap_rank(ec, ec->p_state_a, off);
      unsigned pos;
      const mir_block_t cur_bb = mir_get_cursor(mu, &pos);
      if (!mir_is_null(ec->smap_off_val.items[r])
          && (ec->smap_off_dom.items[r] != 0
              || mir_equals(ec->smap_off_bb.items[r], cur_bb))) {
         slot_idx = ec->smap_off_val.items[r];
      }
      else {
         mir_value_t sp = (r == 0)
            ? ec->p_smap
            : mir_build_array_ref(mu, ec->p_smap, mir_const(mu, ec->t_offset, r));
         slot_idx = mir_build_cast(mu, ec->t_offset, mir_build_load(mu, sp));
         if (ec->in_branch_depth == 0) {
            ec->smap_off_val.items[r] = slot_idx;
            ec->smap_off_bb.items[r] = cur_bb;
            ec->smap_off_dom.items[r] = 1;
         }
         else if (mir_is_null(ec->smap_off_val.items[r])) {
            ec->smap_off_val.items[r] = slot_idx;
            ec->smap_off_bb.items[r] = cur_bb;
            ec->smap_off_dom.items[r] = 0;
         }
      }
      mir_value_t su = mir_build_cast(mu, ec->t_u64, slot_idx);
      bm_idx = mir_build_cast(mu, ec->t_offset,
                              u64_shr(ec, su, u64_const(ec, 6)));
      bm_bit = u64_shl(ec, ec->c_one, u64_and(ec, su, u64_const(ec, 63)));
      slot_u32 = mir_build_cast(mu, ec->t_u32, slot_idx);
   }
   else {
      bm_idx = mir_const(mu, ec->t_offset, off >> 6);
      bm_bit = u64_const(ec, UINT64_C(1) << (off & 63u));
      slot_u32 = mir_const(mu, ec->t_u32, off);
   }

   mir_block_t b_chg   = mir_add_block(mu);
   mir_block_t b_mark  = mir_add_block(mu);
   mir_block_t b_after = mir_add_block(mu);

   mir_value_t nz = u64_nz(ec, diff);
   mir_build_cond(mu, nz, b_chg, b_after);

   ec->in_branch_depth++;

   mir_set_cursor(mu, b_chg, MIR_APPEND);
   mir_value_t bm_ptr = mir_build_array_ref(mu, ec->p_wdirty_bmap, bm_idx);
   mir_value_t bm_val = mir_build_load(mu, bm_ptr);
   mir_value_t is_new = b_not(ec, u64_nz(ec, u64_and(ec, bm_val, bm_bit)));
   mir_build_cond(mu, is_new, b_mark, b_after);

   mir_set_cursor(mu, b_mark, MIR_APPEND);
   mir_build_store(mu, bm_ptr, u64_or(ec, bm_val, bm_bit));
   mir_value_t cnt = mir_build_load(mu, ec->p_wdirty_list);
   mir_value_t next_cnt = mir_build_add(mu, ec->t_u32, cnt,
                                        mir_const(mu, ec->t_u32, 1));
   mir_value_t dst_ptr = mir_build_array_ref(mu, ec->p_wdirty_list,
                                             mir_build_cast(mu, ec->t_offset, next_cnt));
   mir_build_store(mu, dst_ptr, slot_u32);
   mir_build_store(mu, ec->p_wdirty_list, next_cnt);
   mir_build_jump(mu, b_after);

   ec->in_branch_depth--;
   mir_set_cursor(mu, b_after, MIR_APPEND);
}

static void store_eval_to_state(emit_ctx_t *ec, uint32_t slot, const eval_t *ev)
{
   if (!ec->is_4s) {
      emit_bail_if(ec, ev->is_x);
      for (uint32_t w = 0; w < ev->nwords; w++) {
         mir_value_t wdiff = MIR_NULL_VALUE;
         const bool wd = wdirty_slot_wanted(ec, slot + w);
         if (ec->track_changed) {
            if (ec->n_chg_groups > 0) {
               const uint32_t g = ec->s->slot_chg_grp[slot + w];
               if (g < ec->n_chg_groups) {
                  mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
                  wdiff = u64_xor(ec, old_a, ev->a[w]);
                  ec->chg_grp[g] = u64_or(ec, ec->chg_grp[g], wdiff);
               }
               else if (wd) {
                  mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
                  wdiff = u64_xor(ec, old_a, ev->a[w]);
               }
            }
            else {
               mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
               wdiff = u64_xor(ec, old_a, ev->a[w]);
               ec->any_chg = u64_or(ec, ec->any_chg, wdiff);
            }
         }
         else if (wd) {
            mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
            wdiff = u64_xor(ec, old_a, ev->a[w]);
         }
         store_word(ec, ec->p_state_a, slot + w, ev->a[w]);
         if (wd)
            emit_wdirty_mark(ec, slot + w, wdiff);
      }
   }
   else {
      for (uint32_t w = 0; w < ev->nwords; w++) {
         mir_value_t wdiff = MIR_NULL_VALUE;
         const bool wd = wdirty_slot_wanted(ec, slot + w);
         if (ec->track_changed) {
            mir_value_t old_b = load_word(ec, ec->p_state_b, slot + w);
            mir_value_t xb = u64_xor(ec, old_b, ev->b[w]);
            ec->any_b_chg = u64_or(ec, ec->any_b_chg, u64_and(ec, xb, ev->b[w]));
            if (ec->n_chg_groups > 0) {
               const uint32_t g = ec->s->slot_chg_grp[slot + w];
               if (g < ec->n_chg_groups) {
                  mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
                  wdiff = u64_or(ec, u64_xor(ec, old_a, ev->a[w]), xb);
                  ec->chg_grp[g] = u64_or(ec, ec->chg_grp[g], wdiff);
               }
               else if (wd) {
                  mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
                  wdiff = u64_or(ec, u64_xor(ec, old_a, ev->a[w]), xb);
               }
            }
            else {
               mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
               wdiff = u64_or(ec, u64_xor(ec, old_a, ev->a[w]), xb);
               ec->any_chg = u64_or(ec, ec->any_chg, wdiff);
            }
         }
         else if (wd) {
            mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
            mir_value_t old_b = load_word(ec, ec->p_state_b, slot + w);
            wdiff = u64_or(ec, u64_xor(ec, old_a, ev->a[w]),
                           u64_xor(ec, old_b, ev->b[w]));
         }
         store_word(ec, ec->p_state_a, slot + w, ev->a[w]);
         store_word(ec, ec->p_state_b, slot + w, ev->b[w]);
         ec->any_out_b = u64_or(ec, ec->any_out_b, ev->b[w]);
         if (wd)
            emit_wdirty_mark(ec, slot + w, wdiff);
      }
   }
}

static inline bool slot_is_guarded(const emit_ctx_t *ec, uint32_t slot)
{
   if (ec->cur_guarded_count == 0)
      return false;
   uint32_t lo = 0, hi = ec->cur_guarded_count;
   const uint32_t *gs = ec->cur_guarded_slots;
   while (lo < hi) {
      const uint32_t mid = lo + ((hi - lo) >> 1);
      if (gs[mid] < slot)
         lo = mid + 1u;
      else if (gs[mid] > slot)
         hi = mid;
      else
         return true;
   }
   return false;
}

static eval_t load_eval_from_state(emit_ctx_t *ec, uint32_t slot, uint32_t width,
                                   bool is_2s)
{
   eval_t ev = alloc_eval(ec, width);
   ev.is_2s = is_2s;
   for (uint32_t w = 0; w < ev.nwords; w++) {
      ev.a[w] = load_word(ec, ec->p_state_a, slot + w);
      if (ec->is_4s)
         ev.b[w] = is_2s ? ec->c_zero : load_word(ec, ec->p_state_b, slot + w);
   }
   if (!ec->is_4s && !is_2s && slot_is_guarded(ec, slot)) {
      mir_value_t any_b = ec->c_zero;
      for (uint32_t w = 0; w < ev.nwords; w++)
         any_b = u64_or(ec, any_b, load_word(ec, ec->p_state_b, slot + w));
      ev.is_x = u64_nz(ec, any_b);
   }
   return ev;
}

////////////////////////////////////////////////////////////////////////////////
// Constant / State / Operand Resolution

static inline bool net_is_pure_comb(const core_net_t *net)
{
   return !net->is_mem
      && (net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH
                        | CORE_NET_ASTAR_UNFIRED | CORE_NET_SVA_HIST)) == 0
      && net->driver_v >= 0;
}

static int32_t resolve_comb_vert(const core_region_t *r, const core_sched_t *s,
                                 int32_t vid)
{
   for (unsigned depth = 0; depth < 64 && vid >= 0; depth++) {
      const core_vert_t *v = &(r->verts.items[vid]);
      if (v->op != CORE_OP_NET_RD || v->a < 0)
         break;
      const int32_t nid = v->a;
      if (s->net_in_scc[nid])
         break;
      const core_net_t *net = &(r->nets.items[nid]);
      if (!net_is_pure_comb(net))
         break;
      vid = net->driver_v;
   }
   return vid;
}

static eval_t emit_const_eval(emit_ctx_t *ec, const core_vert_t *v)
{
   eval_t ev = alloc_eval(ec, v->width);
   bool any_b = false;
   for (uint32_t w = 0; w < ev.nwords; w++) {
      const uint64_t ca = ec->r->const_a.items[v->const_off + w];
      const uint64_t cb = ec->r->const_b.items[v->const_off + w];
      ev.a[w] = u64_const(ec, ca);
      if (ec->is_4s)
         ev.b[w] = u64_const(ec, cb);
      if (cb != 0)
         any_b = true;
   }
   if (!ec->is_4s && any_b)
      ev.is_x = ec->c_true;
   ev.is_2s = !any_b;
   return ev;
}

static eval_t get_net_val(emit_ctx_t *ec, int32_t nid)
{
   if (ec->ngen[nid] == ec->cur_gen)
      return ec->ncache[nid];

   const uint32_t slot = ec->s->net_slot[nid];
   assert(slot != CORE_NO_SLOT);
   const core_net_t *net = &(ec->r->nets.items[nid]);
   eval_t ev = load_eval_from_state(ec, slot, net->width, net->is_two_state);
   ec->ncache[nid] = ev;
   ec->ngen[nid] = ec->cur_gen;
   return ev;
}

static eval_t get_vert_val(emit_ctx_t *ec, int32_t vid)
{
   bool coerce_2s = false;
   int32_t cur = vid;
   for (unsigned depth = 0; depth < 64 && cur >= 0; depth++) {
      const core_vert_t *cv = &(ec->r->verts.items[cur]);
      if (cv->op != CORE_OP_NET_RD || cv->a < 0)
         break;
      const int32_t nid = cv->a;
      if (ec->s->net_in_scc[nid])
         break;
      const core_net_t *net = &(ec->r->nets.items[nid]);
      if (net->is_two_state)
         coerce_2s = true;
      if (!net_is_pure_comb(net))
         break;
      cur = net->driver_v;
   }
   const int32_t rv = cur;
   assert(rv >= 0);

   eval_t ev;
   if (ec->vgen[rv] == ec->cur_gen) {
      ev = ec->vcache[rv];
   }
   else {
      const core_vert_t *v = &(ec->r->verts.items[rv]);
      if (v->op == CORE_OP_CONST) {
         ev = emit_const_eval(ec, v);
      }
      else if (v->op == CORE_OP_NET_RD && v->a >= 0) {
         ev = get_net_val(ec, v->a);
         ec->vcache[rv] = ev;
         ec->vgen[rv] = ec->cur_gen;
      }
      else {
         // Must be a slotted cross-partition / SCC-back-edge vertex
         const uint32_t slot = ec->s->vert_slot[rv];
         assert(slot != CORE_NO_SLOT);
         ev = load_eval_from_state(ec, slot, v->width, v->is_two_state != 0);
         ec->vcache[rv] = ev;
         ec->vgen[rv] = ec->cur_gen;
      }
   }

   if (coerce_2s && ec->is_4s)
      ev = coerce_eval_to_2s(ec, &ev);
   return ev;
}

////////////////////////////////////////////////////////////////////////////////
// Multi-Word Shift, Arithmetic, Comparison & Bit Manipulation Helpers

static eval_t emit_shift_plane(emit_ctx_t *ec, const mir_value_t *src,
                               uint32_t width, uint32_t nw,
                               mir_value_t sh_lo, mir_value_t sh_hi_nz,
                               core_op_t op, mir_value_t fill_word)
{
   eval_t res = {
      .width  = width,
      .nwords = nw,
      .a      = pool_alloc(ec, nw),
      .b      = NULL,
      .is_x   = MIR_NULL_VALUE,
   };

   if (nw == 1) {
      mir_value_t w0;
      if (op == CORE_OP_SHL)
         w0 = u64_mask(ec, u64_shl(ec, src[0], sh_lo), word_mask(width, 0));
      else if (op == CORE_OP_SHR)
         w0 = u64_shr(ec, src[0], sh_lo);
      else {
         mir_value_t sx = u64_sext_from(ec, src[0], width);
         w0 = u64_mask(ec, u64_sra(ec, sx, sh_lo), word_mask(width, 0));
      }
      if (!mir_equals(sh_hi_nz, ec->c_false)) {
         mir_value_t sat = (op == CORE_OP_ASHR)
            ? u64_mask(ec, fill_word, word_mask(width, 0)) : ec->c_zero;
         w0 = u64_sel(ec, sh_hi_nz, sat, w0);
      }
      res.a[0] = w0;
      return res;
   }

   // Multi-word dynamic shift
   // Build sign-extended top word for ASHR
   mir_value_t *s_ext = pool_alloc(ec, nw);
   for (uint32_t i = 0; i < nw; i++)
      s_ext[i] = src[i];
   if (op == CORE_OP_ASHR && (width & 63u) != 0) {
      const uint64_t hi_mask = ~width_mask64(width & 63u);
      s_ext[nw - 1] = u64_or(ec, src[nw - 1],
                             u64_and(ec, fill_word, u64_const(ec, hi_mask)));
   }

   mir_value_t bsh = u64_and(ec, sh_lo, u64_const(ec, 63));
   mir_value_t wsh = u64_shr(ec, sh_lo, u64_const(ec, 6));
   mir_value_t bsh_nz = u64_nz(ec, bsh);
   mir_value_t inv = u64_sub(ec, u64_const(ec, 64), bsh);
   mir_value_t pad = (op == CORE_OP_ASHR) ? fill_word : ec->c_zero;

   for (uint32_t i = 0; i < nw; i++) {
      // Pick word at (i - wsh) for SHL, or (i + wsh) for SHR/ASHR
      mir_value_t w_main = pad;
      mir_value_t w_adj = pad;

      if (op == CORE_OP_SHL) {
         for (uint32_t k = 0; k <= i; k++) {
            mir_value_t hit = u64_eq(ec, wsh, u64_const(ec, k));
            w_main = u64_sel(ec, hit, s_ext[i - k], w_main);
            if (i > k)
               w_adj = u64_sel(ec, hit, s_ext[i - k - 1], w_adj);
            else
               w_adj = u64_sel(ec, hit, ec->c_zero, w_adj);
         }
         mir_value_t lo_part = u64_shl(ec, w_main, bsh);
         mir_value_t hi_part = u64_sel(ec, bsh_nz, u64_shr(ec, w_adj, inv),
                                       ec->c_zero);
         mir_value_t comb = u64_or(ec, lo_part, hi_part);
         if (!mir_equals(sh_hi_nz, ec->c_false))
            comb = u64_sel(ec, sh_hi_nz, ec->c_zero, comb);
         res.a[i] = u64_mask(ec, comb, word_mask(width, i));
      }
      else {
         for (uint32_t k = 0; i + k < nw; k++) {
            mir_value_t hit = u64_eq(ec, wsh, u64_const(ec, k));
            w_main = u64_sel(ec, hit, s_ext[i + k], w_main);
            if (i + k + 1 < nw)
               w_adj = u64_sel(ec, hit, s_ext[i + k + 1], w_adj);
            else
               w_adj = u64_sel(ec, hit, pad, w_adj);
         }
         mir_value_t lo_part = u64_shr(ec, w_main, bsh);
         mir_value_t hi_part = u64_sel(ec, bsh_nz, u64_shl(ec, w_adj, inv),
                                       ec->c_zero);
         mir_value_t comb = u64_or(ec, lo_part, hi_part);
         if (!mir_equals(sh_hi_nz, ec->c_false))
            comb = u64_sel(ec, sh_hi_nz, pad, comb);
         res.a[i] = u64_mask(ec, comb, word_mask(width, i));
      }
   }
   return res;
}

static void emit_const_shift_plane(emit_ctx_t *ec, const mir_value_t *src,
                                   uint32_t width, uint32_t nw,
                                   uint64_t sh, core_op_t op,
                                   mir_value_t fill_word, mir_value_t *dst)
{
   if (sh >= width) {
      mir_value_t pad = (op == CORE_OP_ASHR) ? fill_word : ec->c_zero;
      for (uint32_t i = 0; i < nw; i++)
         dst[i] = u64_mask(ec, pad, word_mask(width, i));
      return;
   }

   const uint32_t wsh = (uint32_t)(sh / 64u);
   const uint32_t bsh = (uint32_t)(sh & 63u);

   if (op == CORE_OP_SHL) {
      for (uint32_t i = 0; i < nw; i++) {
         if (i < wsh) {
            dst[i] = ec->c_zero;
            continue;
         }
         const uint32_t si = i - wsh;
         mir_value_t v = bsh == 0 ? src[si] : u64_shl(ec, src[si], u64_const(ec, bsh));
         if (bsh != 0 && si > 0)
            v = u64_or(ec, v, u64_shr(ec, src[si - 1], u64_const(ec, 64u - bsh)));
         dst[i] = u64_mask(ec, v, word_mask(width, i));
      }
   }
   else {
      mir_value_t top_ext = src[nw - 1];
      if (op == CORE_OP_ASHR && (width & 63u) != 0) {
         const uint64_t hi_mask = ~width_mask64(width & 63u);
         top_ext = u64_or(ec, top_ext, u64_and(ec, fill_word, u64_const(ec, hi_mask)));
      }
      mir_value_t pad = (op == CORE_OP_ASHR) ? fill_word : ec->c_zero;
      for (uint32_t i = 0; i < nw; i++) {
         const uint32_t si = i + wsh;
         if (si >= nw) {
            dst[i] = u64_mask(ec, pad, word_mask(width, i));
            continue;
         }
         mir_value_t cur = (si == nw - 1) ? top_ext : src[si];
         mir_value_t v = bsh == 0 ? cur : u64_shr(ec, cur, u64_const(ec, bsh));
         if (bsh != 0) {
            mir_value_t nxt = (si + 1 < nw)
               ? ((si + 1 == nw - 1) ? top_ext : src[si + 1]) : pad;
            v = u64_or(ec, v, u64_shl(ec, nxt, u64_const(ec, 64u - bsh)));
         }
         dst[i] = u64_mask(ec, v, word_mask(width, i));
      }
   }
}

static void emit_add_words(emit_ctx_t *ec, const mir_value_t *la,
                           const mir_value_t *ra, uint32_t width, uint32_t nw,
                           mir_value_t *out)
{
   if (nw == 1) {
      out[0] = u64_mask(ec, u64_add(ec, la[0], ra[0]), word_mask(width, 0));
      return;
   }
   mir_value_t carry = ec->c_zero;
   for (uint32_t i = 0; i < nw; i++) {
      mir_value_t s1 = u64_add(ec, la[i], ra[i]);
      mir_value_t c1 = u64_ult(ec, s1, la[i]);
      mir_value_t s2 = u64_add(ec, s1, carry);
      mir_value_t c2 = u64_ult(ec, s2, s1);
      carry = bool_to_u64(ec, mir_build_or(ec->mu, c1, c2));
      out[i] = u64_mask(ec, s2, word_mask(width, i));
   }
}

static void emit_sub_words(emit_ctx_t *ec, const mir_value_t *la,
                           const mir_value_t *ra, uint32_t width, uint32_t nw,
                           mir_value_t *out)
{
   if (nw == 1) {
      out[0] = u64_mask(ec, u64_sub(ec, la[0], ra[0]), word_mask(width, 0));
      return;
   }
   mir_value_t borrow = ec->c_zero;
   for (uint32_t i = 0; i < nw; i++) {
      mir_value_t b1 = u64_ult(ec, la[i], ra[i]);
      mir_value_t d1 = u64_sub(ec, la[i], ra[i]);
      mir_value_t b2 = u64_ult(ec, d1, borrow);
      mir_value_t d2 = u64_sub(ec, d1, borrow);
      borrow = bool_to_u64(ec, mir_build_or(ec->mu, b1, b2));
      out[i] = u64_mask(ec, d2, word_mask(width, i));
   }
}

static void emit_mul_words(emit_ctx_t *ec, const mir_value_t *la,
                           const mir_value_t *ra, uint32_t width, uint32_t nw,
                           mir_value_t *out)
{
   if (nw == 1) {
      out[0] = u64_mask(ec, u64_mul(ec, la[0], ra[0]), word_mask(width, 0));
      return;
   }

   // Schoolbook 32-bit limb multiplication into 2*nw limbs (truncated to nw 64-bit words)
   const uint32_t nl = nw * 2u;
   mir_value_t *al = pool_alloc(ec, nl);
   mir_value_t *bl = pool_alloc(ec, nl);
   mir_value_t *acc = pool_alloc(ec, nl);
   mir_value_t m32 = u64_const(ec, UINT32_MAX);
   mir_value_t sh32 = u64_const(ec, 32);

   for (uint32_t i = 0; i < nw; i++) {
      al[2 * i]     = u64_and(ec, la[i], m32);
      al[2 * i + 1] = u64_shr(ec, la[i], sh32);
      bl[2 * i]     = u64_and(ec, ra[i], m32);
      bl[2 * i + 1] = u64_shr(ec, ra[i], sh32);
      acc[2 * i]     = ec->c_zero;
      acc[2 * i + 1] = ec->c_zero;
   }

   for (uint32_t i = 0; i < nl; i++) {
      mir_value_t carry = ec->c_zero;
      for (uint32_t j = 0; i + j < nl; j++) {
         mir_value_t prod = u64_mul(ec, al[i], bl[j]);
         mir_value_t sum = u64_add(ec, u64_add(ec, acc[i + j], prod), carry);
         acc[i + j] = u64_and(ec, sum, m32);
         carry = u64_shr(ec, sum, sh32);
      }
   }

   for (uint32_t i = 0; i < nw; i++) {
      mir_value_t w = u64_or(ec, acc[2 * i], u64_shl(ec, acc[2 * i + 1], sh32));
      out[i] = u64_mask(ec, w, word_mask(width, i));
   }
}

// Multi-word 2-state comparison: returns t_bool
static mir_value_t emit_cmp_words(emit_ctx_t *ec, core_op_t op,
                                  const mir_value_t *la, const mir_value_t *ra,
                                  uint32_t width, uint32_t nw, bool is_signed)
{
   if (nw == 1) {
      if (is_signed) {
         mir_value_t ls = mir_build_cast(ec->mu, ec->t_offset,
                                         u64_sext_from(ec, la[0], width));
         mir_value_t rs = mir_build_cast(ec->mu, ec->t_offset,
                                         u64_sext_from(ec, ra[0], width));
         mir_cmp_t cc = MIR_CMP_LT;
         switch (op) {
         case CORE_OP_LT: cc = MIR_CMP_LT; break;
         case CORE_OP_LE: cc = MIR_CMP_LEQ; break;
         case CORE_OP_GT: cc = MIR_CMP_GT; break;
         case CORE_OP_GE: cc = MIR_CMP_GEQ; break;
         default: should_not_reach_here();
         }
         return mir_build_cmp(ec->mu, cc, ls, rs);
      }
      mir_vec_op_t vop = MIR_VEC_LT;
      switch (op) {
      case CORE_OP_LT: vop = MIR_VEC_LT; break;
      case CORE_OP_LE: vop = MIR_VEC_LEQ; break;
      case CORE_OP_GT: vop = MIR_VEC_GT; break;
      case CORE_OP_GE: vop = MIR_VEC_GEQ; break;
      default: should_not_reach_here();
      }
      return mir_build_test(ec->mu,
                            mir_build_binary(ec->mu, vop, ec->t_u64, la[0], ra[0]));
   }

   // Multi-word: compute strictly-less (swap for GT/LE, invert for LE/GE)
   const bool swap = (op == CORE_OP_GT || op == CORE_OP_LE);
   const bool inv  = (op == CORE_OP_LE || op == CORE_OP_GE);
   const mir_value_t *xa = swap ? ra : la;
   const mir_value_t *ya = swap ? la : ra;
   const uint64_t sign_bit = UINT64_C(1) << ((width - 1u) & 63u);

   mir_value_t less = ec->c_false;
   for (uint32_t i = 0; i < nw; i++) {
      mir_value_t xv = xa[i];
      mir_value_t yv = ya[i];
      if (is_signed && i == nw - 1u) {
         xv = u64_xor(ec, xv, u64_const(ec, sign_bit));
         yv = u64_xor(ec, yv, u64_const(ec, sign_bit));
      }
      mir_value_t lt_i = u64_ult(ec, xv, yv);
      mir_value_t eq_i = u64_eq(ec, xv, yv);
      less = mir_build_or(ec->mu, lt_i, mir_build_and(ec->mu, eq_i, less));
   }
   return inv ? mir_build_not(ec->mu, less) : less;
}

static eval_t make_all_x_if(emit_ctx_t *ec, mir_value_t is_x, const eval_t *val)
{
   eval_t res = alloc_eval(ec, val->width);
   if (mir_equals(is_x, ec->c_false)) {
      res.is_2s = true;
      for (uint32_t i = 0; i < val->nwords; i++) {
         res.a[i] = val->a[i];
         if (ec->is_4s)
            res.b[i] = ec->c_zero;
      }
      return res;
   }
   for (uint32_t i = 0; i < val->nwords; i++) {
      mir_value_t wm = u64_const(ec, word_mask(val->width, i));
      res.a[i] = u64_sel(ec, is_x, wm, val->a[i]);
      if (ec->is_4s)
         res.b[i] = u64_sel(ec, is_x, wm, ec->c_zero);
   }
   return res;
}

typedef struct {
   bool        is_const;
   mir_value_t const_val;
   mir_value_t base_ptr;
} const_tbl_t;

static const_tbl_t emit_const_table_addr(emit_ctx_t *ec, const uint64_t *vals,
                                         uint32_t count)
{
   assert(count > 0);
   const uint64_t first = vals[0];
   bool all_same = true;
   uint64_t max_val = first;
   for (uint32_t i = 1; i < count; i++) {
      if (vals[i] != first) all_same = false;
      if (vals[i] > max_val) max_val = vals[i];
   }
   if (all_same)
      return (const_tbl_t){ .is_const = true, .const_val = u64_const(ec, first) };

   mir_type_t elem_t;
   if (max_val <= UINT8_MAX)       elem_t = ec->t_u8;
   else if (max_val <= UINT16_MAX) elem_t = ec->t_u16;
   else if (max_val <= UINT32_MAX) elem_t = ec->t_u32;
   else                            elem_t = ec->t_word;

   mir_value_t *elems = pool_alloc(ec, count);
   for (uint32_t i = 0; i < count; i++)
      elems[i] = mir_const(ec->mu, elem_t, (int64_t)vals[i]);

   mir_type_t t_arr = mir_carray_type(ec->mu, count, elem_t);
   mir_value_t arr = mir_const_array(ec->mu, t_arr, elems, count);
   return (const_tbl_t){
      .is_const = false,
      .base_ptr = mir_build_address_of(ec->mu, arr),
   };
}

static inline mir_value_t const_tbl_load(emit_ctx_t *ec, const_tbl_t tbl,
                                         mir_value_t idx_off)
{
   if (tbl.is_const)
      return tbl.const_val;
   mir_value_t ptr = mir_build_array_ref(ec->mu, tbl.base_ptr, idx_off);
   return mir_build_cast(ec->mu, ec->t_u64, mir_build_load(ec->mu, ptr));
}

static mir_value_t emit_pat_match_loop_2s(emit_ctx_t *ec, int32_t vid,
                                          mir_value_t sel_a,
                                          const uint64_t *masks,
                                          const uint64_t *vals,
                                          uint32_t narms)
{
   const_tbl_t t_m = emit_const_table_addr(ec, masks, narms);
   const_tbl_t t_v = emit_const_table_addr(ec, vals, narms);

   mir_value_t k_var = mir_add_var(ec->mu, ec->t_offset, MIR_NULL_STAMP,
                                   ident_sprintf("ca2_%d", vid), MIR_VAR_TEMP);
   mir_build_store(ec->mu, k_var, mir_const(ec->mu, ec->t_offset, 0));

   mir_block_t b_loop = mir_add_block(ec->mu);
   mir_block_t b_next = mir_add_block(ec->mu);
   mir_block_t b_done = mir_add_block(ec->mu);
   mir_build_jump(ec->mu, b_loop);

   mir_set_cursor(ec->mu, b_loop, MIR_APPEND);
   mir_value_t k = mir_build_load(ec->mu, k_var);
   mir_value_t m = const_tbl_load(ec, t_m, k);
   mir_value_t v = const_tbl_load(ec, t_v, k);
   mir_value_t hit = u64_eq(ec, u64_and(ec, sel_a, m), v);
   mir_build_cond(ec->mu, hit, b_done, b_next);

   mir_set_cursor(ec->mu, b_next, MIR_APPEND);
   mir_value_t nk = mir_build_add(ec->mu, ec->t_offset, k,
                                  mir_const(ec->mu, ec->t_offset, 1));
   mir_build_store(ec->mu, k_var, nk);
   mir_value_t cont = mir_build_cmp(ec->mu, MIR_CMP_LT, nk,
                                    mir_const(ec->mu, ec->t_offset, narms));
   mir_build_cond(ec->mu, cont, b_loop, b_done);

   mir_set_cursor(ec->mu, b_done, MIR_APPEND);
   return mir_build_cast(ec->mu, ec->t_u64, mir_build_load(ec->mu, k_var));
}

static mir_value_t emit_pat_match_loop_4s(emit_ctx_t *ec, int32_t vid,
                                          mir_value_t sel_a, mir_value_t sel_b,
                                          uint32_t sel_width,
                                          vlog_case_kind_t ck,
                                          const uint64_t *pat_a,
                                          const uint64_t *pat_b,
                                          uint32_t narms)
{
   const_tbl_t t_pa = emit_const_table_addr(ec, pat_a, narms);
   const_tbl_t t_pb = emit_const_table_addr(ec, pat_b, narms);
   const uint64_t wm = word_mask(sel_width, 0);

   mir_value_t k_var = mir_add_var(ec->mu, ec->t_offset, MIR_NULL_STAMP,
                                   ident_sprintf("ca4_%d", vid), MIR_VAR_TEMP);
   mir_build_store(ec->mu, k_var, mir_const(ec->mu, ec->t_offset, 0));

   mir_block_t b_loop = mir_add_block(ec->mu);
   mir_block_t b_next = mir_add_block(ec->mu);
   mir_block_t b_done = mir_add_block(ec->mu);
   mir_build_jump(ec->mu, b_loop);

   mir_set_cursor(ec->mu, b_loop, MIR_APPEND);
   mir_value_t k = mir_build_load(ec->mu, k_var);
   mir_value_t pa = const_tbl_load(ec, t_pa, k);
   mir_value_t pb = const_tbl_load(ec, t_pb, k);
   mir_value_t diff;
   if (ck == V_CASE_NORMAL) {
      diff = u64_or(ec, u64_xor(ec, sel_a, pa), u64_xor(ec, sel_b, pb));
   }
   else if (ck == V_CASE_Z) {
      mir_value_t zs = u64_and(ec, u64_not(ec, sel_a), sel_b);
      mir_value_t zp = u64_and(ec, u64_not(ec, pa), pb);
      mir_value_t cmp = u64_mask(ec, u64_not(ec, u64_or(ec, zs, zp)), wm);
      mir_value_t d = u64_or(ec, u64_xor(ec, sel_a, pa), u64_xor(ec, sel_b, pb));
      diff = u64_and(ec, d, cmp);
   }
   else {
      mir_value_t cmp = u64_mask(ec, u64_not(ec, u64_or(ec, sel_b, pb)), wm);
      diff = u64_and(ec, u64_xor(ec, sel_a, pa), cmp);
   }
   mir_value_t hit = b_not(ec, u64_nz(ec, diff));
   mir_build_cond(ec->mu, hit, b_done, b_next);

   mir_set_cursor(ec->mu, b_next, MIR_APPEND);
   mir_value_t nk = mir_build_add(ec->mu, ec->t_offset, k,
                                  mir_const(ec->mu, ec->t_offset, 1));
   mir_build_store(ec->mu, k_var, nk);
   mir_value_t cont = mir_build_cmp(ec->mu, MIR_CMP_LT, nk,
                                    mir_const(ec->mu, ec->t_offset, narms));
   mir_build_cond(ec->mu, cont, b_loop, b_done);

   mir_set_cursor(ec->mu, b_done, MIR_APPEND);
   return mir_build_cast(ec->mu, ec->t_u64, mir_build_load(ec->mu, k_var));
}

////////////////////////////////////////////////////////////////////////////////
// Core Vertex Emission

static eval_t emit_vert(emit_ctx_t *ec, int32_t vid)
{
   const core_vert_t *v = &(ec->r->verts.items[vid]);
   const uint32_t width = v->width;
   const uint32_t nw = core_nwords(width);

   switch (v->op) {
   case CORE_OP_CONST:
      return emit_const_eval(ec, v);

   case CORE_OP_NET_RD:
      return get_net_val(ec, v->a);

   case CORE_OP_MEM_RD:
      {
         const int32_t mem_nid = v->a;
         const core_net_t *mem = &(ec->r->nets.items[mem_nid]);
         const uint32_t mem_idx = ec->s->mem_idx_of_net[mem_nid];
         assert(mem_idx != CORE_NO_SLOT);
         const uint32_t stride = core_nwords(mem->width);
         const bool oob_zero = ec->r->two_state_mode
            || (v->flags & CORE_VERT_OOB_ZERO) != 0;
         eval_t addr = get_vert_val(ec, v->b);

         // Bounds check: addr_hi == 0 && addr_a < mem_depth (and addr_b == 0 in 4s)
         mir_value_t hi_or = ec->c_zero;
         for (uint32_t i = 1; i < addr.nwords; i++)
            hi_or = u64_or(ec, hi_or, addr.a[i]);
         mir_value_t in_b = mir_build_and(
            ec->mu,
            mir_build_not(ec->mu, u64_nz(ec, hi_or)),
            u64_ult(ec, addr.a[0], u64_const(ec, mem->mem_depth)));
         if (ec->is_4s) {
            mir_value_t addr_def = mir_build_not(ec->mu, u64_nz(ec, eval_or_b(ec, &addr)));
            in_b = mir_build_and(ec->mu, in_b, addr_def);
         }

         mir_value_t ma_ptr = mir_build_load(
            ec->mu, ptr_at(ec, ec->p_mem_a, mem_idx));
         mir_value_t mb_ptr = mir_build_load(
            ec->mu, ptr_at(ec, ec->p_mem_b, mem_idx));

         // 4-state memories are stored bit-inverted (stored = logical ^ wm)
         // so zero-backed OS pages represent all-X without faulting untouched
         // memory at reset.
         const bool inv = !mem->is_two_state;
         const bool guarded = !ec->is_4s && !oob_zero && inv
            && (v->flags & CORE_VERT_GUARDED_MEM_RD) != 0 && v->c >= 0;
         eval_t res = alloc_eval(ec, mem->width);

         if (guarded) {
            eval_t gv = get_vert_val(ec, v->c);
            emit_bail_if(ec, gv.is_x);
            mir_value_t g_act = u64_nz(ec, gv.a[0]);
            if (v->flags & CORE_VERT_GUARD_INV)
               g_act = mir_build_not(ec->mu, g_act);

            mir_value_t *tmp_vars = pool_alloc(ec, stride);
            for (uint32_t w = 0; w < stride; w++) {
               tmp_vars[w] = mir_add_var(ec->mu, ec->t_u64, MIR_NULL_STAMP,
                                         ident_sprintf("mrd_%u_%u", (unsigned)vid, w),
                                         MIR_VAR_TEMP);
               mir_build_store(ec->mu, tmp_vars[w], ec->c_zero);
            }

            mir_block_t b_act    = mir_add_block(ec->mu);
            mir_block_t b_chk_b  = mir_add_block(ec->mu);
            mir_block_t b_load_a = mir_add_block(ec->mu);
            mir_block_t b_done   = mir_add_block(ec->mu);
            mir_build_cond(ec->mu, g_act, b_act, b_done);
            ec->in_branch_depth++;

            mir_set_cursor(ec->mu, b_act, MIR_APPEND);
            mir_value_t oob = mir_build_not(ec->mu, in_b);
            emit_bail_if(ec, or_bool(ec, addr.is_x, oob));

            mir_value_t idx_off = mir_build_cast(ec->mu, ec->t_offset, addr.a[0]);
            if (stride > 1)
               idx_off = mir_build_mul(ec->mu, ec->t_offset, idx_off,
                                       mir_const(ec->mu, ec->t_offset, stride));

            mir_value_t mc_ptr = mir_build_load(
               ec->mu, ptr_at(ec, ec->p_mem_clean, mem_idx));
            mir_value_t blk = u64_shr(ec, addr.a[0], u64_const(ec, 6));
            mir_value_t mc_off = mir_build_cast(
               ec->mu, ec->t_offset, u64_shr(ec, blk, u64_const(ec, 6)));
            mir_value_t mc_w = mir_build_load(
               ec->mu, mir_build_array_ref(ec->mu, mc_ptr, mc_off));
            mir_value_t is_clean = u64_nz(
               ec, u64_and(ec, mc_w,
                           u64_shl(ec, ec->c_one,
                                   u64_and(ec, blk, u64_const(ec, 63)))));
            mir_build_cond(ec->mu, is_clean, b_load_a, b_chk_b);

            mir_set_cursor(ec->mu, b_chk_b, MIR_APPEND);
            mir_value_t any_mb = ec->c_zero;
            for (uint32_t w = 0; w < stride; w++) {
               const uint64_t wm = word_mask(mem->width, w);
               mir_value_t woff = w == 0 ? idx_off
                  : mir_build_add(ec->mu, ec->t_offset, idx_off,
                                  mir_const(ec->mu, ec->t_offset, w));
               mir_value_t mb = mir_build_load(
                  ec->mu, mir_build_array_ref(ec->mu, mb_ptr, woff));
               mb = u64_mask(ec, u64_xor(ec, mb, u64_const(ec, wm)), wm);
               any_mb = u64_or(ec, any_mb, mb);
            }
            emit_bail_if(ec, u64_nz(ec, any_mb));
            mir_build_jump(ec->mu, b_load_a);

            mir_set_cursor(ec->mu, b_load_a, MIR_APPEND);
            for (uint32_t w = 0; w < stride; w++) {
               const uint64_t wm = word_mask(mem->width, w);
               mir_value_t woff = w == 0 ? idx_off
                  : mir_build_add(ec->mu, ec->t_offset, idx_off,
                                  mir_const(ec->mu, ec->t_offset, w));
               mir_value_t raw_a = mir_build_load(
                  ec->mu, mir_build_array_ref(ec->mu, ma_ptr, woff));
               mir_value_t la = u64_mask(
                  ec, u64_xor(ec, raw_a, u64_const(ec, wm)), wm);
               mir_build_store(ec->mu, tmp_vars[w], la);
            }
            mir_build_jump(ec->mu, b_done);

            ec->in_branch_depth--;
            mir_set_cursor(ec->mu, b_done, MIR_APPEND);
            for (uint32_t w = 0; w < stride; w++)
               res.a[w] = mir_build_load(ec->mu, tmp_vars[w]);
            return res;
         }

         if (!ec->is_4s) {
            if (oob_zero) {
               emit_bail_if(ec, addr.is_x);
            }
            else {
               mir_value_t oob = mir_build_not(ec->mu, in_b);
               emit_bail_if(ec, or_bool(ec, addr.is_x, oob));
            }
         }

         mir_value_t safe_idx = (ec->is_4s || oob_zero)
            ? u64_sel(ec, in_b, addr.a[0], ec->c_zero) : addr.a[0];
         mir_value_t idx_off = mir_build_cast(ec->mu, ec->t_offset, safe_idx);
         if (stride > 1)
            idx_off = mir_build_mul(ec->mu, ec->t_offset, idx_off,
                                    mir_const(ec->mu, ec->t_offset, stride));

         if (!ec->is_4s) {
            if (!oob_zero && inv) {
               mir_value_t mc_ptr = mir_build_load(
                  ec->mu, ptr_at(ec, ec->p_mem_clean, mem_idx));
               mir_value_t blk = u64_shr(ec, safe_idx, u64_const(ec, 6));
               mir_value_t mc_off = mir_build_cast(
                  ec->mu, ec->t_offset, u64_shr(ec, blk, u64_const(ec, 6)));
               mir_value_t mc_w = mir_build_load(
                  ec->mu, mir_build_array_ref(ec->mu, mc_ptr, mc_off));
               mir_value_t is_clean = u64_nz(
                  ec, u64_and(ec, mc_w,
                              u64_shl(ec, ec->c_one,
                                      u64_and(ec, blk, u64_const(ec, 63)))));
               mir_block_t b_chk_b  = mir_add_block(ec->mu);
               mir_block_t b_load_a = mir_add_block(ec->mu);
               mir_build_cond(ec->mu, is_clean, b_load_a, b_chk_b);
               ec->in_branch_depth++;

               mir_set_cursor(ec->mu, b_chk_b, MIR_APPEND);
               mir_value_t any_mb = ec->c_zero;
               for (uint32_t w = 0; w < stride; w++) {
                  const uint64_t wm = word_mask(mem->width, w);
                  mir_value_t woff = w == 0 ? idx_off
                     : mir_build_add(ec->mu, ec->t_offset, idx_off,
                                     mir_const(ec->mu, ec->t_offset, w));
                  mir_value_t mb = mir_build_load(
                     ec->mu, mir_build_array_ref(ec->mu, mb_ptr, woff));
                  mb = u64_mask(ec, u64_xor(ec, mb, u64_const(ec, wm)), wm);
                  any_mb = u64_or(ec, any_mb, mb);
               }
               emit_bail_if(ec, u64_nz(ec, any_mb));
               mir_build_jump(ec->mu, b_load_a);

               ec->in_branch_depth--;
               mir_set_cursor(ec->mu, b_load_a, MIR_APPEND);
            }
            for (uint32_t w = 0; w < stride; w++) {
               const uint64_t wm = word_mask(mem->width, w);
               mir_value_t woff = w == 0 ? idx_off
                  : mir_build_add(ec->mu, ec->t_offset, idx_off,
                                  mir_const(ec->mu, ec->t_offset, w));
               mir_value_t raw_a = mir_build_load(
                  ec->mu, mir_build_array_ref(ec->mu, ma_ptr, woff));
               mir_value_t la = u64_mask(
                  ec, inv ? u64_xor(ec, raw_a, u64_const(ec, wm)) : raw_a, wm);
               res.a[w] = oob_zero
                  ? u64_sel(ec, in_b, la, ec->c_zero) : la;
            }
         }
         else {
            for (uint32_t w = 0; w < stride; w++) {
               const uint64_t wm = word_mask(mem->width, w);
               mir_value_t woff = w == 0 ? idx_off
                  : mir_build_add(ec->mu, ec->t_offset, idx_off,
                                  mir_const(ec->mu, ec->t_offset, w));
               mir_value_t raw_a = mir_build_load(
                  ec->mu, mir_build_array_ref(ec->mu, ma_ptr, woff));
               mir_value_t raw_b = mir_build_load(
                  ec->mu, mir_build_array_ref(ec->mu, mb_ptr, woff));
               mir_value_t la = u64_mask(
                  ec, inv ? u64_xor(ec, raw_a, u64_const(ec, wm)) : raw_a, wm);
               mir_value_t lb = u64_mask(
                  ec, inv ? u64_xor(ec, raw_b, u64_const(ec, wm)) : raw_b, wm);
               mir_value_t oob_v = oob_zero
                  ? ec->c_zero : u64_const(ec, wm);
               res.a[w] = u64_sel(ec, in_b, la, oob_v);
               res.b[w] = u64_sel(ec, in_b, lb, oob_v);
            }
         }
         return res;
      }

   case CORE_OP_COERCE_2S:
      {
         eval_t av = get_vert_val(ec, v->a);
         if (!ec->is_4s) {
            emit_bail_if(ec, av.is_x);
            eval_t res = alloc_eval(ec, width);
            for (uint32_t i = 0; i < nw; i++)
               res.a[i] = u64_mask(ec, av.a[i], word_mask(width, i));
            return res;
         }
         eval_t res = alloc_eval(ec, width);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            res.a[i] = u64_mask(ec, u64_and(ec, av.a[i], u64_not(ec, av.b[i])), wm);
            res.b[i] = ec->c_zero;
         }
         return res;
      }

   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, width);
         if (!ec->is_4s) {
            res.is_x = av.is_x;
            for (uint32_t i = 0; i < nw; i++)
               res.a[i] = u64_mask(ec, av.a[i], word_mask(width, i));
            return res;
         }
         const bool is_tri1 = (v->op == CORE_OP_TRI1);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            res.a[i] = is_tri1
               ? u64_mask(ec, u64_or(ec, av.a[i], av.b[i]), wm)
               : u64_mask(ec, av.a[i], wm);
            res.b[i] = u64_mask(ec, u64_and(ec, av.a[i], av.b[i]), wm);
         }
         return res;
      }

   case CORE_OP_NOT:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, width);
         res.is_x = av.is_x;
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            if (!ec->is_4s)
               res.a[i] = u64_mask(ec, u64_not(ec, av.a[i]), wm);
            else {
               res.b[i] = av.b[i];
               res.a[i] = u64_mask(ec, u64_or(ec, u64_not(ec, av.a[i]), av.b[i]), wm);
            }
         }
         return res;
      }

   case CORE_OP_LNOT:
   case CORE_OP_RED_NOR:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, 1);
         res.is_x = av.is_x;
         mir_value_t any_d1 = eval_is_def1(ec, &av);
         mir_value_t no_d1 = b_not(ec, any_d1);
         res.a[0] = bool_to_u64(ec, no_d1);
         if (ec->is_4s) {
            mir_value_t any_u = u64_nz(ec, eval_or_b(ec, &av));
            res.b[0] = bool_to_u64(ec, b_and(ec, no_d1, any_u));
         }
         return res;
      }

   case CORE_OP_RED_OR:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, 1);
         res.is_x = av.is_x;
         mir_value_t any_d1 = eval_is_def1(ec, &av);
         if (!ec->is_4s) {
            res.a[0] = bool_to_u64(ec, any_d1);
         }
         else {
            mir_value_t any_u = u64_nz(ec, eval_or_b(ec, &av));
            res.a[0] = bool_to_u64(ec, b_or(ec, any_d1, any_u));
            res.b[0] = bool_to_u64(ec, b_and(ec, b_not(ec, any_d1), any_u));
         }
         return res;
      }

   case CORE_OP_RED_AND:
   case CORE_OP_RED_NAND:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, 1);
         res.is_x = av.is_x;
         // Definite-0 bits: ~a & ~b & wm
         mir_value_t d0_acc = ec->c_zero;
         for (uint32_t i = 0; i < av.nwords; i++) {
            const uint64_t wm = word_mask(av.width, i);
            mir_value_t na = u64_not(ec, av.a[i]);
            mir_value_t z = ec->is_4s
               ? u64_and(ec, na, u64_not(ec, av.b[i])) : na;
            d0_acc = u64_or(ec, d0_acc, u64_mask(ec, z, wm));
         }
         mir_value_t any_d0 = u64_nz(ec, d0_acc);
         mir_value_t no_d0 = b_not(ec, any_d0);
         if (!ec->is_4s) {
            res.a[0] = bool_to_u64(ec, v->op == CORE_OP_RED_AND ? no_d0 : any_d0);
         }
         else {
            mir_value_t any_u = u64_nz(ec, eval_or_b(ec, &av));
            res.b[0] = bool_to_u64(ec, b_and(ec, no_d0, any_u));
            if (v->op == CORE_OP_RED_AND)
               res.a[0] = bool_to_u64(ec, no_d0);
            else
               res.a[0] = bool_to_u64(ec, b_or(ec, any_d0, any_u));
         }
         return res;
      }

   case CORE_OP_RED_XOR:
   case CORE_OP_RED_XNOR:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, 1);
         res.is_x = av.is_x;
         mir_value_t p = av.a[0];
         for (uint32_t i = 1; i < av.nwords; i++)
            p = u64_xor(ec, p, av.a[i]);
         for (uint32_t sh = 32; sh > 0; sh >>= 1) {
            if (sh < av.width || av.nwords > 1)
               p = u64_xor(ec, p, u64_shr(ec, p, u64_const(ec, sh)));
         }
         p = u64_and(ec, p, ec->c_one);
         if (v->op == CORE_OP_RED_XNOR)
            p = u64_xor(ec, p, ec->c_one);
         if (!ec->is_4s) {
            res.a[0] = p;
         }
         else {
            mir_value_t any_u = u64_nz(ec, eval_or_b(ec, &av));
            res.a[0] = u64_sel(ec, any_u, ec->c_one, p);
            res.b[0] = bool_to_u64(ec, any_u);
         }
         return res;
      }

   case CORE_OP_NEG:
      {
         eval_t av = get_vert_val(ec, v->a);
         mir_value_t *zeros = pool_alloc(ec, nw);
         for (uint32_t i = 0; i < nw; i++)
            zeros[i] = ec->c_zero;
         eval_t tmp = alloc_eval(ec, width);
         emit_sub_words(ec, zeros, av.a, width, nw, tmp.a);
         if (!ec->is_4s) {
            tmp.is_x = av.is_x;
            return tmp;
         }
         return make_all_x_if(ec, u64_nz(ec, eval_or_b(ec, &av)), &tmp);
      }

   case CORE_OP_ZEXT:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, width);
         res.is_x = av.is_x;
         const uint32_t copy = MIN(av.nwords, nw);
         for (uint32_t i = 0; i < copy; i++) {
            const uint64_t wm = word_mask(width, i);
            res.a[i] = u64_mask(ec, av.a[i], wm);
            if (ec->is_4s)
               res.b[i] = u64_mask(ec, av.b[i], wm);
         }
         for (uint32_t i = copy; i < nw; i++) {
            res.a[i] = ec->c_zero;
            if (ec->is_4s)
               res.b[i] = ec->c_zero;
         }
         return res;
      }

   case CORE_OP_SEXT:
      {
         eval_t av = get_vert_val(ec, v->a);
         eval_t res = alloc_eval(ec, width);
         res.is_x = av.is_x;
         const uint32_t sw = av.width;
         const uint32_t msb_w = (sw - 1u) / 64u;
         const uint32_t msb_b = (sw - 1u) & 63u;
         mir_value_t sa = u64_and(ec, u64_shr(ec, av.a[msb_w], u64_const(ec, msb_b)),
                                  ec->c_one);
         mir_value_t fa = u64_sub(ec, ec->c_zero, sa);
         mir_value_t fb = ec->c_zero;
         if (ec->is_4s) {
            mir_value_t sb = u64_and(ec, u64_shr(ec, av.b[msb_w], u64_const(ec, msb_b)),
                                     ec->c_one);
            fb = u64_sub(ec, ec->c_zero, sb);
         }

         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            if (i < msb_w) {
               res.a[i] = u64_mask(ec, av.a[i], wm);
               if (ec->is_4s) res.b[i] = u64_mask(ec, av.b[i], wm);
            }
            else if (i == msb_w) {
               const uint32_t rem = sw & 63u;
               if (rem != 0) {
                  const uint64_t hi_m = ~width_mask64(rem);
                  res.a[i] = u64_mask(ec, u64_or(ec, av.a[i], u64_mask(ec, fa, hi_m)), wm);
                  if (ec->is_4s)
                     res.b[i] = u64_mask(ec, u64_or(ec, av.b[i], u64_mask(ec, fb, hi_m)), wm);
               }
               else {
                  res.a[i] = u64_mask(ec, av.a[i], wm);
                  if (ec->is_4s) res.b[i] = u64_mask(ec, av.b[i], wm);
               }
            }
            else {
               res.a[i] = u64_mask(ec, fa, wm);
               if (ec->is_4s) res.b[i] = u64_mask(ec, fb, wm);
            }
         }
         return res;
      }

   case CORE_OP_AND:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, width);
         res.is_2s = (lv.is_2s && rv.is_2s) || (v->is_two_state != 0);
         if (!ec->is_4s) {
            if (!mir_is_null(lv.is_x) && mir_is_null(rv.is_x))
               res.is_x = mir_build_and(ec->mu, lv.is_x, u64_nz(ec, eval_or_a(ec, &rv)));
            else if (mir_is_null(lv.is_x) && !mir_is_null(rv.is_x))
               res.is_x = mir_build_and(ec->mu, rv.is_x, u64_nz(ec, eval_or_a(ec, &lv)));
            else
               res.is_x = or_bool(ec, lv.is_x, rv.is_x);
         }
         for (uint32_t i = 0; i < nw; i++) {
            if (!ec->is_4s || (lv.is_2s && rv.is_2s)) {
               res.a[i] = u64_and(ec, lv.a[i], rv.a[i]);
               if (ec->is_4s) res.b[i] = ec->c_zero;
            }
            else {
               mir_value_t rb = u64_or(
                  ec,
                  u64_and(ec, lv.b[i], u64_or(ec, rv.a[i], rv.b[i])),
                  u64_and(ec, rv.b[i], u64_or(ec, lv.a[i], lv.b[i])));
               res.b[i] = rb;
               res.a[i] = u64_or(ec, u64_and(ec, lv.a[i], rv.a[i]), rb);
            }
         }
         return res;
      }

   case CORE_OP_OR:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, width);
         res.is_2s = (lv.is_2s && rv.is_2s) || (v->is_two_state != 0);
         if (!ec->is_4s) {
            if (!mir_is_null(lv.is_x) && mir_is_null(rv.is_x)) {
               mir_value_t not_r = ec->c_zero;
               for (uint32_t i = 0; i < nw; i++) {
                  const uint64_t wm = word_mask(width, i);
                  not_r = u64_or(ec, not_r, u64_mask(ec, u64_not(ec, rv.a[i]), wm));
               }
               res.is_x = mir_build_and(ec->mu, lv.is_x, u64_nz(ec, not_r));
            }
            else if (mir_is_null(lv.is_x) && !mir_is_null(rv.is_x)) {
               mir_value_t not_l = ec->c_zero;
               for (uint32_t i = 0; i < nw; i++) {
                  const uint64_t wm = word_mask(width, i);
                  not_l = u64_or(ec, not_l, u64_mask(ec, u64_not(ec, lv.a[i]), wm));
               }
               res.is_x = mir_build_and(ec->mu, rv.is_x, u64_nz(ec, not_l));
            }
            else {
               res.is_x = or_bool(ec, lv.is_x, rv.is_x);
            }
         }
         for (uint32_t i = 0; i < nw; i++) {
            if (!ec->is_4s || (lv.is_2s && rv.is_2s)) {
               res.a[i] = u64_or(ec, lv.a[i], rv.a[i]);
               if (ec->is_4s) res.b[i] = ec->c_zero;
            }
            else {
               mir_value_t d1_l = u64_and(ec, lv.a[i], u64_not(ec, lv.b[i]));
               mir_value_t d1_r = u64_and(ec, rv.a[i], u64_not(ec, rv.b[i]));
               mir_value_t rb = u64_or(
                  ec,
                  u64_and(ec, lv.b[i], u64_not(ec, d1_r)),
                  u64_and(ec, rv.b[i], u64_not(ec, d1_l)));
               res.b[i] = rb;
               res.a[i] = u64_or(ec, u64_or(ec, d1_l, d1_r), rb);
            }
         }
         return res;
      }

   case CORE_OP_XOR:
   case CORE_OP_XNOR:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, width);
         res.is_2s = (lv.is_2s && rv.is_2s) || (v->is_two_state != 0);
         res.is_x = or_bool(ec, lv.is_x, rv.is_x);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            mir_value_t x = u64_xor(ec, lv.a[i], rv.a[i]);
            if (v->op == CORE_OP_XNOR)
               x = u64_not(ec, x);
            if (!ec->is_4s || (lv.is_2s && rv.is_2s)) {
               res.a[i] = u64_mask(ec, x, wm);
               if (ec->is_4s) res.b[i] = ec->c_zero;
            }
            else {
               mir_value_t rb = u64_or(ec, lv.b[i], rv.b[i]);
               res.b[i] = rb;
               res.a[i] = u64_mask(ec, u64_or(ec, x, rb), wm);
            }
         }
         return res;
      }

   case CORE_OP_ADD:
   case CORE_OP_SUB:
   case CORE_OP_MUL:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t tmp = alloc_eval(ec, width);
         if (v->op == CORE_OP_ADD)
            emit_add_words(ec, lv.a, rv.a, width, nw, tmp.a);
         else if (v->op == CORE_OP_SUB)
            emit_sub_words(ec, lv.a, rv.a, width, nw, tmp.a);
         else
            emit_mul_words(ec, lv.a, rv.a, width, nw, tmp.a);

         if (!ec->is_4s) {
            tmp.is_x = or_bool(ec, lv.is_x, rv.is_x);
            return tmp;
         }
         mir_value_t any_u = u64_nz(ec, u64_or(ec, eval_or_b(ec, &lv),
                                               eval_or_b(ec, &rv)));
         return make_all_x_if(ec, any_u, &tmp);
      }

   case CORE_OP_DIV:
   case CORE_OP_MOD:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         const bool is_div = (v->op == CORE_OP_DIV);
         mir_value_t div_zero = mir_build_not(ec->mu, u64_nz(ec, eval_or_a(ec, &rv)));

         if (nw == 1) {
            if (!ec->is_4s && !ec->r->two_state_mode) {
               mir_value_t bail = or_bool(ec, or_bool(ec, lv.is_x, rv.is_x),
                                          div_zero);
               if (v->is_signed && width == 64) {
                  mir_value_t is_min = u64_eq(ec, lv.a[0], u64_const(ec, (uint64_t)INT64_MIN));
                  mir_value_t is_m1 = u64_eq(ec, rv.a[0], ec->c_all1);
                  bail = or_bool(ec, bail, mir_build_and(ec->mu, is_min, is_m1));
               }
               emit_bail_if(ec, bail);

               eval_t res = alloc_eval(ec, width);
               if (v->is_signed) {
                  mir_value_t sl = mir_build_cast(ec->mu, ec->t_offset,
                                                  u64_sext_from(ec, lv.a[0], width));
                  mir_value_t sr = mir_build_cast(ec->mu, ec->t_offset,
                                                  u64_sext_from(ec, rv.a[0], width));
                  mir_value_t q = is_div
                     ? mir_build_div(ec->mu, ec->t_offset, sl, sr)
                     : mir_build_rem(ec->mu, ec->t_offset, sl, sr);
                  res.a[0] = u64_mask(ec, mir_build_cast(ec->mu, ec->t_u64, q),
                                      word_mask(width, 0));
               }
               else if (width < 64) {
                  mir_value_t sl = mir_build_cast(ec->mu, ec->t_offset, lv.a[0]);
                  mir_value_t sr = mir_build_cast(ec->mu, ec->t_offset, rv.a[0]);
                  mir_value_t q = is_div
                     ? mir_build_div(ec->mu, ec->t_offset, sl, sr)
                     : mir_build_rem(ec->mu, ec->t_offset, sl, sr);
                  res.a[0] = u64_mask(ec, mir_build_cast(ec->mu, ec->t_u64, q),
                                      word_mask(width, 0));
               }
               else {
                  res.a[0] = mir_build_binary(
                     ec->mu, is_div ? MIR_VEC_DIV : MIR_VEC_MOD,
                     ec->t_u64, lv.a[0], rv.a[0]);
               }
               return res;
            }

            // Safe division/mod: guard against 0 and INT64_MIN / -1
            if (!ec->is_4s)
               emit_bail_if(ec, or_bool(ec, lv.is_x, rv.is_x));
            mir_value_t any_u = ec->is_4s
               ? u64_nz(ec, u64_or(ec, lv.b[0], rv.b[0])) : ec->c_false;
            mir_value_t bad = mir_build_or(ec->mu, any_u, div_zero);
            mir_value_t safe_r = u64_sel(ec, bad, ec->c_one, rv.a[0]);
            mir_value_t safe_l = u64_sel(ec, bad, ec->c_zero, lv.a[0]);
            mir_value_t q_u64;
            if (v->is_signed) {
               mir_value_t is_ovf = ec->c_false;
               if (width == 64) {
                  is_ovf = mir_build_and(
                     ec->mu,
                     u64_eq(ec, safe_l, u64_const(ec, (uint64_t)INT64_MIN)),
                     u64_eq(ec, safe_r, ec->c_all1));
                  safe_r = u64_sel(ec, is_ovf, ec->c_one, safe_r);
               }
               mir_value_t sl = mir_build_cast(ec->mu, ec->t_offset,
                                               u64_sext_from(ec, safe_l, width));
               mir_value_t sr = mir_build_cast(ec->mu, ec->t_offset,
                                               u64_sext_from(ec, safe_r, width));
               mir_value_t q = is_div
                  ? mir_build_div(ec->mu, ec->t_offset, sl, sr)
                  : mir_build_rem(ec->mu, ec->t_offset, sl, sr);
               q_u64 = u64_mask(ec, mir_build_cast(ec->mu, ec->t_u64, q),
                                word_mask(width, 0));
               if (width == 64) {
                  mir_value_t ovf_val = is_div
                     ? u64_const(ec, (uint64_t)INT64_MIN) : ec->c_zero;
                  q_u64 = u64_sel(ec, is_ovf, ovf_val, q_u64);
               }
            }
            else if (width < 64) {
               mir_value_t sl = mir_build_cast(ec->mu, ec->t_offset, safe_l);
               mir_value_t sr = mir_build_cast(ec->mu, ec->t_offset, safe_r);
               mir_value_t q = is_div
                  ? mir_build_div(ec->mu, ec->t_offset, sl, sr)
                  : mir_build_rem(ec->mu, ec->t_offset, sl, sr);
               q_u64 = u64_mask(ec, mir_build_cast(ec->mu, ec->t_u64, q),
                                word_mask(width, 0));
            }
            else {
               q_u64 = mir_build_binary(
                  ec->mu, is_div ? MIR_VEC_DIV : MIR_VEC_MOD,
                  ec->t_u64, safe_l, safe_r);
            }
            eval_t res = alloc_eval(ec, width);
            mir_value_t bad_v = ec->r->two_state_mode
               ? ec->c_zero : u64_const(ec, word_mask(width, 0));
            res.a[0] = u64_sel(ec, bad, bad_v, q_u64);
            if (ec->is_4s)
               res.b[0] = u64_sel(ec, bad, bad_v, ec->c_zero);
            return res;
         }

         // Wide (>64-bit) div/mod: restoring binary long division via MIR loop
         if (!ec->is_4s) {
            if (ec->r->two_state_mode)
               emit_bail_if(ec, or_bool(ec, lv.is_x, rv.is_x));
            else
               emit_bail_if(ec, or_bool(ec, or_bool(ec, lv.is_x, rv.is_x), div_zero));
         }

         mir_value_t any_u = ec->is_4s
            ? u64_nz(ec, u64_or(ec, eval_or_b(ec, &lv), eval_or_b(ec, &rv)))
            : ec->c_false;
         mir_value_t bad = mir_build_or(ec->mu, any_u, div_zero);

         // Handle signedness by taking magnitudes
         mir_value_t neg_l = ec->c_false, neg_r = ec->c_false;
         mir_value_t *num_a = pool_alloc(ec, nw);
         mir_value_t *den_a = pool_alloc(ec, nw);
         mir_value_t *zeros = pool_alloc(ec, nw);
         for (uint32_t i = 0; i < nw; i++)
            zeros[i] = ec->c_zero;

         if (v->is_signed) {
            const uint32_t mb = (width - 1u) & 63u;
            neg_l = u64_nz(ec, u64_and(ec, u64_shr(ec, lv.a[nw - 1], u64_const(ec, mb)), ec->c_one));
            neg_r = u64_nz(ec, u64_and(ec, u64_shr(ec, rv.a[nw - 1], u64_const(ec, mb)), ec->c_one));
            mir_value_t *nl = pool_alloc(ec, nw);
            mir_value_t *nr = pool_alloc(ec, nw);
            emit_sub_words(ec, zeros, lv.a, width, nw, nl);
            emit_sub_words(ec, zeros, rv.a, width, nw, nr);
            for (uint32_t i = 0; i < nw; i++) {
               num_a[i] = u64_sel(ec, neg_l, nl[i], lv.a[i]);
               den_a[i] = u64_sel(ec, neg_r, nr[i], rv.a[i]);
            }
         }
         else {
            for (uint32_t i = 0; i < nw; i++) {
               num_a[i] = lv.a[i];
               den_a[i] = rv.a[i];
            }
         }

         mir_value_t *q_vars = pool_alloc(ec, nw);
         mir_value_t *r_vars = pool_alloc(ec, nw);
         for (uint32_t i = 0; i < nw; i++) {
            q_vars[i] = mir_add_var(ec->mu, ec->t_u64, MIR_NULL_STAMP,
                                    ident_sprintf("dq_%d_%u", vid, i), MIR_VAR_TEMP);
            r_vars[i] = mir_add_var(ec->mu, ec->t_u64, MIR_NULL_STAMP,
                                    ident_sprintf("dr_%d_%u", vid, i), MIR_VAR_TEMP);
            mir_build_store(ec->mu, q_vars[i], ec->c_zero);
            mir_build_store(ec->mu, r_vars[i], ec->c_zero);
         }
         mir_value_t bit_var = mir_add_var(ec->mu, ec->t_offset, MIR_NULL_STAMP,
                                           ident_sprintf("dbit_%d", vid), MIR_VAR_TEMP);
         mir_build_store(ec->mu, bit_var, mir_const(ec->mu, ec->t_offset, (int64_t)width - 1));

         mir_block_t b_loop = mir_add_block(ec->mu);
         mir_block_t b_done = mir_add_block(ec->mu);
         mir_build_cond(ec->mu, bad, b_done, b_loop);

         mir_set_cursor(ec->mu, b_loop, MIR_APPEND);
         mir_value_t bi = mir_build_load(ec->mu, bit_var);
         mir_value_t bi_u = mir_build_cast(ec->mu, ec->t_u64, bi);
         mir_value_t bw = u64_shr(ec, bi_u, u64_const(ec, 6));
         mir_value_t bb = u64_and(ec, bi_u, u64_const(ec, 63));
         mir_value_t nword = ec->c_zero;
         for (uint32_t i = 0; i < nw; i++)
            nword = u64_sel(ec, u64_eq(ec, bw, u64_const(ec, i)), num_a[i], nword);
         mir_value_t nbit = u64_and(ec, u64_shr(ec, nword, bb), ec->c_one);

         // rem = (rem << 1) | nbit
         mir_value_t *rem_cur = pool_alloc(ec, nw);
         mir_value_t carry = nbit;
         for (uint32_t i = 0; i < nw; i++) {
            mir_value_t rv_i = mir_build_load(ec->mu, r_vars[i]);
            mir_value_t nxt_c = u64_shr(ec, rv_i, u64_const(ec, 63));
            rem_cur[i] = u64_mask(ec, u64_or(ec, u64_shl(ec, rv_i, ec->c_one), carry),
                                  word_mask(width, i));
            carry = nxt_c;
         }

         mir_value_t ge = emit_cmp_words(ec, CORE_OP_GE, rem_cur, den_a,
                                         width, nw, false);
         mir_value_t *rem_sub = pool_alloc(ec, nw);
         emit_sub_words(ec, rem_cur, den_a, width, nw, rem_sub);

         mir_value_t qbit = u64_shl(ec, ec->c_one, bb);
         for (uint32_t i = 0; i < nw; i++) {
            mir_build_store(ec->mu, r_vars[i], u64_sel(ec, ge, rem_sub[i], rem_cur[i]));
            mir_value_t qv = mir_build_load(ec->mu, q_vars[i]);
            mir_value_t set_q = mir_build_and(ec->mu, ge, u64_eq(ec, bw, u64_const(ec, i)));
            mir_build_store(ec->mu, q_vars[i], u64_sel(ec, set_q, u64_or(ec, qv, qbit), qv));
         }

         mir_value_t next_bi = mir_build_sub(ec->mu, ec->t_offset, bi,
                                             mir_const(ec->mu, ec->t_offset, 1));
         mir_build_store(ec->mu, bit_var, next_bi);
         mir_value_t cont = mir_build_cmp(ec->mu, MIR_CMP_GEQ, next_bi,
                                          mir_const(ec->mu, ec->t_offset, 0));
         mir_build_cond(ec->mu, cont, b_loop, b_done);

         mir_set_cursor(ec->mu, b_done, MIR_APPEND);
         eval_t raw = alloc_eval(ec, width);
         for (uint32_t i = 0; i < nw; i++)
            raw.a[i] = mir_build_load(ec->mu, is_div ? q_vars[i] : r_vars[i]);

         if (v->is_signed) {
            mir_value_t neg_res = is_div
               ? mir_build_xor(ec->mu, neg_l, neg_r) : neg_l;
            mir_value_t *negated = pool_alloc(ec, nw);
            emit_sub_words(ec, zeros, raw.a, width, nw, negated);
            for (uint32_t i = 0; i < nw; i++)
               raw.a[i] = u64_sel(ec, neg_res, negated[i], raw.a[i]);
         }
         if (!ec->is_4s)
            return raw;
         if (ec->r->two_state_mode) {
            for (uint32_t i = 0; i < nw; i++)
               raw.b[i] = ec->c_zero;
            return raw;
         }
         return make_all_x_if(ec, bad, &raw);
      }

   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
      {
         eval_t lv = get_vert_val(ec, v->a);
         const int32_t rrv = resolve_comb_vert(ec->r, ec->s, v->b);
         const core_vert_t *rv_node = &(ec->r->verts.items[rrv]);

         // Fast path for constant 2-state shift amount
         if (rv_node->op == CORE_OP_CONST) {
            bool r_has_x = false;
            bool r_hi_nz = false;
            for (uint32_t i = 0; i < rv_node->const_nwords; i++) {
               if (ec->r->const_b.items[rv_node->const_off + i] != 0)
                  r_has_x = true;
               if (i > 0 && ec->r->const_a.items[rv_node->const_off + i] != 0)
                  r_hi_nz = true;
            }
            if (r_has_x) {
               eval_t res = alloc_eval(ec, width);
               if (!ec->is_4s) {
                  res.is_x = ec->c_true;
                  for (uint32_t i = 0; i < nw; i++) res.a[i] = ec->c_zero;
               }
               else {
                  for (uint32_t i = 0; i < nw; i++) {
                     mir_value_t wm = u64_const(ec, word_mask(width, i));
                     res.a[i] = wm;
                     res.b[i] = wm;
                  }
               }
               return res;
            }

            const uint64_t sh = r_hi_nz ? (uint64_t)width
               : ec->r->const_a.items[rv_node->const_off];
            eval_t res = alloc_eval(ec, width);
            res.is_x = lv.is_x;
            const uint32_t msb_b = (width - 1u) & 63u;
            mir_value_t fill_a = (v->op == CORE_OP_ASHR)
               ? u64_sub(ec, ec->c_zero,
                         u64_and(ec, u64_shr(ec, lv.a[nw - 1], u64_const(ec, msb_b)), ec->c_one))
               : ec->c_zero;
            emit_const_shift_plane(ec, lv.a, width, nw, sh, v->op, fill_a, res.a);
            if (ec->is_4s) {
               mir_value_t fill_b = (v->op == CORE_OP_ASHR)
                  ? u64_sub(ec, ec->c_zero,
                            u64_and(ec, u64_shr(ec, lv.b[nw - 1], u64_const(ec, msb_b)), ec->c_one))
                  : ec->c_zero;
               emit_const_shift_plane(ec, lv.b, width, nw, sh, v->op, fill_b, res.b);
            }
            return res;
         }

         // Dynamic shift
         eval_t rv = get_vert_val(ec, v->b);
         mir_value_t hi_or = ec->c_zero;
         for (uint32_t i = 1; i < rv.nwords; i++)
            hi_or = u64_or(ec, hi_or, rv.a[i]);
         mir_value_t sh_hi_nz = u64_nz(ec, hi_or);

         const uint32_t msb_b = (width - 1u) & 63u;
         mir_value_t fill_a = (v->op == CORE_OP_ASHR)
            ? u64_sub(ec, ec->c_zero,
                      u64_and(ec, u64_shr(ec, lv.a[nw - 1], u64_const(ec, msb_b)), ec->c_one))
            : ec->c_zero;
         eval_t pa = emit_shift_plane(ec, lv.a, width, nw, rv.a[0], sh_hi_nz,
                                      v->op, fill_a);
         if (!ec->is_4s) {
            pa.is_x = or_bool(ec, lv.is_x, rv.is_x);
            return pa;
         }

         mir_value_t fill_b = (v->op == CORE_OP_ASHR)
            ? u64_sub(ec, ec->c_zero,
                      u64_and(ec, u64_shr(ec, lv.b[nw - 1], u64_const(ec, msb_b)), ec->c_one))
            : ec->c_zero;
         eval_t pb = emit_shift_plane(ec, lv.b, width, nw, rv.a[0], sh_hi_nz,
                                      v->op, fill_b);
         mir_value_t rhs_u = u64_nz(ec, eval_or_b(ec, &rv));
         eval_t res = alloc_eval(ec, width);
         for (uint32_t i = 0; i < nw; i++) {
            mir_value_t wm = u64_const(ec, word_mask(width, i));
            res.a[i] = u64_sel(ec, rhs_u, wm, pa.a[i]);
            res.b[i] = u64_sel(ec, rhs_u, wm, pb.a[i]);
         }
         return res;
      }

   case CORE_OP_EQ:
   case CORE_OP_NEQ:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, 1);
         if (!ec->is_4s) {
            mir_value_t diff = ec->c_zero;
            for (uint32_t i = 0; i < lv.nwords; i++)
               diff = u64_or(ec, diff, u64_xor(ec, lv.a[i], rv.a[i]));
            mir_value_t neq = u64_nz(ec, diff);
            mir_value_t cmp = (v->op == CORE_OP_EQ)
               ? mir_build_not(ec->mu, neq) : neq;
            res.a[0] = bool_to_u64(ec, cmp);
            res.is_x = or_bool(ec, lv.is_x, rv.is_x);
            return res;
         }
         mir_value_t unk = ec->c_zero;
         mir_value_t kdiff = ec->c_zero;
         for (uint32_t i = 0; i < lv.nwords; i++) {
            mir_value_t uw = u64_or(ec, lv.b[i], rv.b[i]);
            unk = u64_or(ec, unk, uw);
            kdiff = u64_or(ec, kdiff,
                           u64_and(ec, u64_xor(ec, lv.a[i], rv.a[i]),
                                   u64_not(ec, uw)));
         }
         mir_value_t has_diff = u64_nz(ec, kdiff);
         mir_value_t has_unk = u64_nz(ec, unk);
         mir_value_t no_diff = mir_build_not(ec->mu, has_diff);
         mir_value_t rb = mir_build_and(ec->mu, no_diff, has_unk);
         mir_value_t ra = (v->op == CORE_OP_EQ)
            ? no_diff : b_or(ec, has_diff, has_unk);
         res.a[0] = bool_to_u64(ec, ra);
         res.b[0] = bool_to_u64(ec, rb);
         return res;
      }

   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, 1);
         if (!ec->is_4s) {
            // If one side is an X/Z constant and the other is 2-state, CEQ is
            // definitely 0 (CNEQ is 1) ONLY if the non-const side is guaranteed 2s!
            // If either side has dynamic is_x, bail conservatively.
            const int32_t lrv = resolve_comb_vert(ec->r, ec->s, v->a);
            const int32_t rrv = resolve_comb_vert(ec->r, ec->s, v->b);
            const bool l_cx = ec->r->verts.items[lrv].op == CORE_OP_CONST
               && !mir_is_null(lv.is_x);
            const bool r_cx = ec->r->verts.items[rrv].op == CORE_OP_CONST
               && !mir_is_null(rv.is_x);
            if ((l_cx && mir_is_null(rv.is_x)) || (r_cx && mir_is_null(lv.is_x))) {
               res.a[0] = (v->op == CORE_OP_CEQ) ? ec->c_zero : ec->c_one;
               return res;
            }
            res.is_x = or_bool(ec, lv.is_x, rv.is_x);
            mir_value_t diff = ec->c_zero;
            for (uint32_t i = 0; i < lv.nwords; i++)
               diff = u64_or(ec, diff, u64_xor(ec, lv.a[i], rv.a[i]));
            mir_value_t neq = u64_nz(ec, diff);
            res.a[0] = bool_to_u64(ec, v->op == CORE_OP_CEQ
                                   ? mir_build_not(ec->mu, neq) : neq);
            return res;
         }
         mir_value_t diff = ec->c_zero;
         for (uint32_t i = 0; i < lv.nwords; i++) {
            diff = u64_or(ec, diff, u64_xor(ec, lv.a[i], rv.a[i]));
            diff = u64_or(ec, diff, u64_xor(ec, lv.b[i], rv.b[i]));
         }
         mir_value_t neq = u64_nz(ec, diff);
         res.a[0] = bool_to_u64(ec, v->op == CORE_OP_CEQ
                                ? mir_build_not(ec->mu, neq) : neq);
         res.b[0] = ec->c_zero;
         return res;
      }

   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, 1);
         mir_value_t cmp = emit_cmp_words(ec, v->op, lv.a, rv.a,
                                          lv.width, lv.nwords, v->is_signed != 0);
         if (!ec->is_4s) {
            res.a[0] = bool_to_u64(ec, cmp);
            res.is_x = or_bool(ec, lv.is_x, rv.is_x);
            return res;
         }
         mir_value_t any_u = u64_nz(ec, u64_or(ec, eval_or_b(ec, &lv),
                                               eval_or_b(ec, &rv)));
         res.a[0] = bool_to_u64(ec, b_or(ec, any_u, cmp));
         res.b[0] = bool_to_u64(ec, any_u);
         return res;
      }

   case CORE_OP_LAND:
   case CORE_OP_LOR:
      {
         eval_t lv = get_vert_val(ec, v->a);
         eval_t rv = get_vert_val(ec, v->b);
         eval_t res = alloc_eval(ec, 1);
         if (!ec->is_4s) {
            mir_value_t lt = u64_nz(ec, eval_or_a(ec, &lv));
            mir_value_t rt = u64_nz(ec, eval_or_a(ec, &rv));
            res.a[0] = bool_to_u64(ec, v->op == CORE_OP_LAND
                                   ? b_and(ec, lt, rt)
                                   : b_or(ec, lt, rt));
            res.is_x = or_bool(ec, lv.is_x, rv.is_x);
            return res;
         }
         mir_value_t d1_l = eval_is_def1(ec, &lv);
         mir_value_t d1_r = eval_is_def1(ec, &rv);
         mir_value_t d0_l = eval_is_def0(ec, &lv);
         mir_value_t d0_r = eval_is_def0(ec, &rv);
         mir_value_t is_t = (v->op == CORE_OP_LAND)
            ? b_and(ec, d1_l, d1_r)
            : b_or(ec, d1_l, d1_r);
         mir_value_t is_f = (v->op == CORE_OP_LAND)
            ? b_or(ec, d0_l, d0_r)
            : b_and(ec, d0_l, d0_r);
         mir_value_t not_f = b_not(ec, is_f);
         mir_value_t is_x = b_not(ec, b_or(ec, is_t, is_f));
         res.a[0] = bool_to_u64(ec, not_f);
         res.b[0] = bool_to_u64(ec, is_x);
         return res;
      }

   case CORE_OP_MUX_IF:
      {
         eval_t cv = get_vert_val(ec, v->a);
         eval_t tv = get_vert_val(ec, v->b);
         eval_t fv = get_vert_val(ec, v->c);
         mir_value_t cond = eval_is_def1(ec, &cv);
         eval_t res = alloc_eval(ec, width);
         res.is_2s = (tv.is_2s && fv.is_2s) || (v->is_two_state != 0);
         for (uint32_t i = 0; i < nw; i++) {
            res.a[i] = u64_sel(ec, cond, tv.a[i], fv.a[i]);
            if (ec->is_4s)
               res.b[i] = res.is_2s ? ec->c_zero : u64_sel(ec, cond, tv.b[i], fv.b[i]);
         }
         if (!ec->is_4s) {
            mir_value_t arm_x = MIR_NULL_VALUE;
            if (!mir_is_null(tv.is_x) || !mir_is_null(fv.is_x)) {
               mir_value_t tx = mir_is_null(tv.is_x) ? ec->c_false : tv.is_x;
               mir_value_t fx = mir_is_null(fv.is_x) ? ec->c_false : fv.is_x;
               arm_x = mir_build_select(ec->mu, ec->t_bool, cond, tx, fx);
            }
            res.is_x = or_bool(ec, cv.is_x, arm_x);
         }
         return res;
      }

   case CORE_OP_TERNARY:
      {
         eval_t cv = get_vert_val(ec, v->a);
         eval_t tv = get_vert_val(ec, v->b);
         eval_t fv = get_vert_val(ec, v->c);
         eval_t res = alloc_eval(ec, width);
         if (!ec->is_4s) {
            mir_value_t cond = u64_nz(ec, eval_or_a(ec, &cv));
            for (uint32_t i = 0; i < nw; i++)
               res.a[i] = u64_sel(ec, cond, tv.a[i], fv.a[i]);
            mir_value_t arm_x = MIR_NULL_VALUE;
            if (!mir_is_null(tv.is_x) || !mir_is_null(fv.is_x)) {
               mir_value_t tx = mir_is_null(tv.is_x) ? ec->c_false : tv.is_x;
               mir_value_t fx = mir_is_null(fv.is_x) ? ec->c_false : fv.is_x;
               arm_x = mir_build_select(ec->mu, ec->t_bool, cond, tx, fx);
            }
            res.is_x = or_bool(ec, cv.is_x, arm_x);
            return res;
         }

         if (cv.is_2s) {
            mir_value_t cond = u64_nz(ec, eval_or_a(ec, &cv));
            res.is_2s = (tv.is_2s && fv.is_2s) || (v->is_two_state != 0);
            for (uint32_t i = 0; i < nw; i++) {
               res.a[i] = u64_sel(ec, cond, tv.a[i], fv.a[i]);
               res.b[i] = res.is_2s ? ec->c_zero : u64_sel(ec, cond, tv.b[i], fv.b[i]);
            }
            return res;
         }

         mir_value_t is_t = eval_is_def1(ec, &cv);
         mir_value_t is_f = eval_is_def0(ec, &cv);
         for (uint32_t i = 0; i < nw; i++) {
            mir_value_t mb = u64_or(ec, u64_or(ec, tv.b[i], fv.b[i]),
                                    u64_xor(ec, tv.a[i], fv.a[i]));
            mir_value_t ma = u64_or(ec, tv.a[i], mb);
            res.a[i] = u64_sel(ec, is_t, tv.a[i], u64_sel(ec, is_f, fv.a[i], ma));
            res.b[i] = u64_sel(ec, is_t, tv.b[i], u64_sel(ec, is_f, fv.b[i], mb));
         }
         return res;
      }

   case CORE_OP_CASE_MATCH:
      {
         const vlog_case_kind_t ck = (vlog_case_kind_t)v->subkind;
         eval_t sv = get_vert_val(ec, v->a);
         const int32_t prv = resolve_comb_vert(ec->r, ec->s, v->b);
         const core_vert_t *pv_node = &(ec->r->verts.items[prv]);
         eval_t res = alloc_eval(ec, 1);

         if (!ec->is_4s) {
            if (pv_node->op == CORE_OP_CONST) {
               // Fast constant-mask case / casez / casex in 2-state!
               mir_value_t diff = ec->c_zero;
               bool impossible = false;
               for (uint32_t i = 0; i < sv.nwords; i++) {
                  const uint64_t pa = ec->r->const_a.items[pv_node->const_off + i];
                  const uint64_t pb = ec->r->const_b.items[pv_node->const_off + i];
                  uint64_t cmp_m = word_mask(sv.width, i);
                  if (ck == V_CASE_NORMAL) {
                     if (pb != 0) { impossible = true; break; }
                  }
                  else if (ck == V_CASE_Z) {
                     if ((pa & pb) != 0) { impossible = true; break; }
                     const uint64_t z_m = ~pa & pb;
                     cmp_m &= ~z_m;
                  }
                  else {
                     // V_CASE_X: X and Z in pattern are don't-care
                     cmp_m &= ~pb;
                  }
                  if (cmp_m != 0) {
                     mir_value_t d = u64_and(ec,
                                             u64_xor(ec, sv.a[i], u64_const(ec, pa & cmp_m)),
                                             u64_const(ec, cmp_m));
                     diff = u64_or(ec, diff, d);
                  }
               }
               res.is_x = sv.is_x;
               res.a[0] = impossible ? ec->c_zero
                  : bool_to_u64(ec, mir_build_not(ec->mu, u64_nz(ec, diff)));
               return res;
            }
            eval_t pv = get_vert_val(ec, v->b);
            res.is_x = or_bool(ec, sv.is_x, pv.is_x);
            mir_value_t diff = ec->c_zero;
            for (uint32_t i = 0; i < sv.nwords; i++)
               diff = u64_or(ec, diff, u64_xor(ec, sv.a[i], pv.a[i]));
            res.a[0] = bool_to_u64(ec, mir_build_not(ec->mu, u64_nz(ec, diff)));
            return res;
         }

         eval_t pv = get_vert_val(ec, v->b);
         mir_value_t diff = ec->c_zero;
         for (uint32_t i = 0; i < sv.nwords; i++) {
            const uint64_t wm = word_mask(sv.width, i);
            if (ck == V_CASE_NORMAL) {
               diff = u64_or(ec, diff, u64_xor(ec, sv.a[i], pv.a[i]));
               diff = u64_or(ec, diff, u64_xor(ec, sv.b[i], pv.b[i]));
            }
            else if (ck == V_CASE_Z) {
               mir_value_t zs = u64_and(ec, u64_not(ec, sv.a[i]), sv.b[i]);
               mir_value_t zp = u64_and(ec, u64_not(ec, pv.a[i]), pv.b[i]);
               mir_value_t cmp = u64_mask(ec, u64_not(ec, u64_or(ec, zs, zp)), wm);
               mir_value_t d = u64_or(ec, u64_xor(ec, sv.a[i], pv.a[i]),
                                      u64_xor(ec, sv.b[i], pv.b[i]));
               diff = u64_or(ec, diff, u64_and(ec, d, cmp));
            }
            else {
               // V_CASE_X: X and Z on either side are don't-care
               mir_value_t dc = u64_or(ec, sv.b[i], pv.b[i]);
               mir_value_t cmp = u64_mask(ec, u64_not(ec, dc), wm);
               diff = u64_or(ec, diff, u64_and(ec, u64_xor(ec, sv.a[i], pv.a[i]), cmp));
            }
         }
         res.a[0] = bool_to_u64(ec, mir_build_not(ec->mu, u64_nz(ec, diff)));
         res.b[0] = ec->c_zero;
         res.is_2s = true;
         return res;
      }

   case CORE_OP_CASE_SEL:
      {
         const int32_t *args = ec->r->arg_pool.items + v->arg_off;
         const uint32_t narms = (v->nargs > 0) ? (v->nargs - 1u) / 2u : 0u;
         eval_t def_v = get_vert_val(ec, args[0]);
         eval_t res = alloc_eval(ec, width);
         for (uint32_t w = 0; w < nw; w++) {
            res.a[w] = def_v.a[w];
            if (ec->is_4s) res.b[w] = def_v.b[w];
         }
         res.is_x = def_v.is_x;

         // Walk backwards so arm 0 has highest priority
         for (int a = (int)narms - 1; a >= 0; a--) {
            eval_t pred = get_vert_val(ec, args[1 + 2 * a]);
            eval_t val  = get_vert_val(ec, args[2 + 2 * a]);
            mir_value_t p_true = eval_is_def1(ec, &pred);
            for (uint32_t w = 0; w < nw; w++) {
               res.a[w] = u64_sel(ec, p_true, val.a[w], res.a[w]);
               if (ec->is_4s)
                  res.b[w] = u64_sel(ec, p_true, val.b[w], res.b[w]);
            }
            if (!ec->is_4s) {
               mir_value_t arm_x = res.is_x;
               if (!mir_is_null(val.is_x) || !mir_is_null(res.is_x)) {
                  mir_value_t vx = mir_is_null(val.is_x) ? ec->c_false : val.is_x;
                  mir_value_t rx = mir_is_null(res.is_x) ? ec->c_false : res.is_x;
                  arm_x = mir_build_select(ec->mu, ec->t_bool, p_true, vx, rx);
               }
               res.is_x = or_bool(ec, pred.is_x, arm_x);
            }
         }
         return res;
      }

   case CORE_OP_CASE_ARM:
      {
         eval_t res = alloc_eval(ec, 32);
         res.is_2s = true;
         if (ec->is_4s)
            res.b[0] = ec->c_zero;

         if (v->subkind == CORE_ARM_PREDS) {
            const int32_t *args = ec->r->arg_pool.items + v->arg_off;
            mir_value_t idx = u64_const(ec, v->nargs);
            for (int a = (int)v->nargs - 1; a >= 0; a--) {
               eval_t pred = get_vert_val(ec, args[a]);
               mir_value_t pt = eval_is_def1(ec, &pred);
               idx = u64_sel(ec, pt, u64_const(ec, (uint64_t)a), idx);
               if (!ec->is_4s)
                  res.is_x = or_bool(ec, res.is_x, pred.is_x);
            }
            res.a[0] = idx;
            return res;
         }

         // Constant-pattern priority encoder (LOOP or ROM), sel.width <= 64
         eval_t sv = get_vert_val(ec, v->a);
         const uint32_t narms = v->nargs;
         const vlog_case_kind_t ck = (vlog_case_kind_t)v->ins_width;
         const uint64_t *pa = ec->r->const_a.items + v->const_off;
         const uint64_t *pb = ec->r->const_b.items + v->const_off;
         const uint64_t wm = word_mask(sv.width, 0);

         // Precompute 2-state (mask, val) pairs for each arm
         uint64_t *masks = xmalloc_array(MAX(1u, narms), sizeof(uint64_t));
         uint64_t *vals  = xmalloc_array(MAX(1u, narms), sizeof(uint64_t));
         bool any_pat_b = false;
         for (uint32_t k = 0; k < narms; k++) {
            if (pb[k] != 0) any_pat_b = true;
            if (ck == V_CASE_NORMAL) {
               if (pb[k] != 0) { masks[k] = 0; vals[k] = 1; }
               else            { masks[k] = wm; vals[k] = pa[k] & wm; }
            }
            else if (ck == V_CASE_Z) {
               if ((pa[k] & pb[k]) != 0) { masks[k] = 0; vals[k] = 1; }
               else {
                  const uint64_t zm = ~pa[k] & pb[k];
                  masks[k] = wm & ~zm;
                  vals[k] = pa[k] & masks[k];
               }
            }
            else {
               masks[k] = wm & ~pb[k];
               vals[k] = pa[k] & masks[k];
            }
         }

         if (v->subkind == CORE_ARM_PAT_ROM && sv.width <= 10) {
            const uint32_t rom_sz = 1u << sv.width;
            uint64_t *rom = xmalloc_array(rom_sz, sizeof(uint64_t));
            for (uint32_t s = 0; s < rom_sz; s++) {
               uint32_t hit = narms;
               for (uint32_t k = 0; k < narms; k++) {
                  if ((s & masks[k]) == vals[k]) { hit = k; break; }
               }
               rom[s] = hit;
            }
            const_tbl_t t_rom = emit_const_table_addr(ec, rom, rom_sz);
            free(rom);

            mir_value_t sel_off = mir_build_cast(ec->mu, ec->t_offset,
                                                 u64_mask(ec, sv.a[0], wm));
            if (!ec->is_4s || mir_equals(sv.b[0], ec->c_zero)) {
               res.a[0] = const_tbl_load(ec, t_rom, sel_off);
               res.is_x = sv.is_x;
            }
            else if (ck == V_CASE_NORMAL && !any_pat_b) {
               mir_value_t is_2s = b_not(ec, u64_nz(ec, sv.b[0]));
               res.a[0] = u64_sel(ec, is_2s, const_tbl_load(ec, t_rom, sel_off),
                                  u64_const(ec, narms));
            }
            else {
               // Fast path if sel_b == 0: 1 ROM load; cold path if sel has X/Z: exact 4s loop
               mir_value_t rv = mir_add_var(ec->mu, ec->t_u64, MIR_NULL_STAMP,
                                            ident_sprintf("car_%d", vid), MIR_VAR_TEMP);
               mir_block_t b_fast = mir_add_block(ec->mu);
               mir_block_t b_slow = mir_add_block(ec->mu);
               mir_block_t b_join = mir_add_block(ec->mu);
               mir_build_cond(ec->mu, u64_nz(ec, sv.b[0]), b_slow, b_fast);

               ec->in_branch_depth++;
               mir_set_cursor(ec->mu, b_fast, MIR_APPEND);
               mir_build_store(ec->mu, rv, const_tbl_load(ec, t_rom, sel_off));
               mir_build_jump(ec->mu, b_join);

               mir_set_cursor(ec->mu, b_slow, MIR_APPEND);
               mir_value_t slow_res = emit_pat_match_loop_4s(
                  ec, vid, sv.a[0], sv.b[0], sv.width, ck, pa, pb, narms);
               mir_build_store(ec->mu, rv, slow_res);
               mir_build_jump(ec->mu, b_join);
               ec->in_branch_depth--;

               mir_set_cursor(ec->mu, b_join, MIR_APPEND);
               res.a[0] = mir_build_load(ec->mu, rv);
            }
         }
         else {
            // CORE_ARM_PAT_LOOP
            if (!ec->is_4s || mir_equals(sv.b[0], ec->c_zero)) {
               res.a[0] = emit_pat_match_loop_2s(ec, vid, sv.a[0],
                                                 masks, vals, narms);
               res.is_x = sv.is_x;
            }
            else {
               res.a[0] = emit_pat_match_loop_4s(
                  ec, vid, sv.a[0], sv.b[0], sv.width, ck, pa, pb, narms);
            }
         }

         free(masks);
         free(vals);
         return res;
      }

   case CORE_OP_CONST_LUT:
      {
         eval_t iv = get_vert_val(ec, v->a);
         const uint32_t nent = v->nargs;
         mir_value_t idx_off = mir_build_cast(ec->mu, ec->t_offset, iv.a[0]);
         eval_t res = alloc_eval(ec, width);
         res.is_2s = (v->is_two_state != 0);

         mir_value_t any_b = ec->c_zero;
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t *ta = ec->r->const_a.items + v->const_off + w * nent;
            const_tbl_t tbl_a = emit_const_table_addr(ec, ta, nent);
            res.a[w] = const_tbl_load(ec, tbl_a, idx_off);

            if (v->is_two_state) {
               if (ec->is_4s)
                  res.b[w] = ec->c_zero;
            }
            else {
               const uint64_t *tb = ec->r->const_b.items + v->const_off + w * nent;
               const_tbl_t tbl_b = emit_const_table_addr(ec, tb, nent);
               mir_value_t bv = const_tbl_load(ec, tbl_b, idx_off);
               if (ec->is_4s)
                  res.b[w] = bv;
               else
                  any_b = u64_or(ec, any_b, bv);
            }
         }

         if (!ec->is_4s) {
            mir_value_t lut_x = mir_equals(any_b, ec->c_zero)
               ? MIR_NULL_VALUE : u64_nz(ec, any_b);
            res.is_x = or_bool(ec, iv.is_x, lut_x);
         }
         return res;
      }

   case CORE_OP_EXTRACT:
      {
         eval_t sv = get_vert_val(ec, v->a);
         const uint32_t lo = v->bit_lo;
         if (lo == 0 && width == sv.width)
            return sv;

         eval_t res = alloc_eval(ec, width);
         const bool oob = (lo + width > sv.width);
         res.is_x = (!ec->is_4s && !ec->r->two_state_mode && oob)
            ? ec->c_true : sv.is_x;

         for (uint32_t w = 0; w < nw; w++) {
            const uint32_t sb = lo + w * 64u;
            const uint32_t sw = sb / 64u;
            const uint32_t bo = sb & 63u;
            const uint64_t wm = word_mask(width, w);

            mir_value_t va = ec->c_zero;
            mir_value_t vb = ec->c_zero;
            if (sw < sv.nwords) {
               va = (bo == 0) ? sv.a[sw] : u64_shr(ec, sv.a[sw], u64_const(ec, bo));
               if (ec->is_4s)
                  vb = (bo == 0) ? sv.b[sw] : u64_shr(ec, sv.b[sw], u64_const(ec, bo));
               if (bo != 0 && sw + 1u < sv.nwords) {
                  mir_value_t sh = u64_const(ec, 64u - bo);
                  va = u64_or(ec, va, u64_shl(ec, sv.a[sw + 1u], sh));
                  if (ec->is_4s)
                     vb = u64_or(ec, vb, u64_shl(ec, sv.b[sw + 1u], sh));
               }
            }

            if (ec->is_4s && !ec->r->two_state_mode && sb + 64u > sv.width) {
               // Out-of-range bits in this word become X (a=1, b=1)
               uint64_t oob_m = wm;
               if (sb < sv.width) {
                  const uint32_t valid_bits = sv.width - sb;
                  oob_m = wm & ~width_mask64(valid_bits);
               }
               if (oob_m != 0) {
                  va = u64_or(ec, va, u64_const(ec, oob_m));
                  vb = u64_or(ec, vb, u64_const(ec, oob_m));
               }
            }

            res.a[w] = u64_mask(ec, va, wm);
            if (ec->is_4s)
               res.b[w] = u64_mask(ec, vb, wm);
         }
         return res;
      }

   case CORE_OP_DYN_EXTRACT:
      {
         eval_t sv = get_vert_val(ec, v->a);
         eval_t iv = get_vert_val(ec, v->b);
         const bool oob_zero = ec->r->two_state_mode
            || (v->flags & CORE_VERT_OOB_ZERO) != 0;

         // Decode signed two's-complement bit offset s_idx (may be negative from -:)
         mir_value_t s_idx = (iv.width < 64u)
            ? u64_sext_from(ec, iv.a[0], iv.width) : iv.a[0];
         mir_value_t is_neg = u64_nz(ec, u64_and(ec, s_idx,
                                                 u64_const(ec, UINT64_C(1) << 63)));
         mir_value_t hi_ok = ec->c_true;
         if (iv.nwords > 1) {
            mir_value_t hi_diff = ec->c_zero;
            for (uint32_t i = 1; i < iv.nwords; i++) {
               mir_value_t exp = u64_sel(
                  ec, is_neg, u64_const(ec, word_mask(iv.width, i)), ec->c_zero);
               hi_diff = u64_or(ec, hi_diff, u64_xor(ec, iv.a[i], exp));
            }
            hi_ok = mir_build_not(ec->mu, u64_nz(ec, hi_diff));
         }
         mir_value_t neg_idx = u64_sub(ec, ec->c_zero, s_idx);
         mir_value_t pos_ok = mir_build_and(
            ec->mu,
            mir_build_and(ec->mu, hi_ok, mir_build_not(ec->mu, is_neg)),
            u64_ult(ec, s_idx, u64_const(ec, sv.width)));
         mir_value_t neg_ok = mir_build_and(
            ec->mu,
            mir_build_and(ec->mu, hi_ok, is_neg),
            u64_ult(ec, neg_idx, u64_const(ec, width)));

         if (!ec->is_4s) {
            if (!oob_zero) {
               mir_value_t full_ok = mir_build_and(
                  ec->mu,
                  mir_build_and(ec->mu, hi_ok, mir_build_not(ec->mu, is_neg)),
                  (sv.width >= width)
                     ? u64_ult(ec, s_idx, u64_const(ec, sv.width - width + 1u))
                     : ec->c_false);
               emit_bail_if(ec, or_bool(ec, or_bool(ec, sv.is_x, iv.is_x),
                                        mir_build_not(ec->mu, full_ok)));
               eval_t sh = emit_shift_plane(ec, sv.a, sv.width, sv.nwords,
                                            s_idx, ec->c_false, CORE_OP_SHR, ec->c_zero);
               eval_t res = alloc_eval(ec, width);
               for (uint32_t w = 0; w < nw; w++)
                  res.a[w] = u64_mask(ec, w < sv.nwords ? sh.a[w] : ec->c_zero,
                                      word_mask(width, w));
               return res;
            }

            emit_bail_if(ec, or_bool(ec, sv.is_x, iv.is_x));
            eval_t psh = emit_shift_plane(ec, sv.a, sv.width, sv.nwords,
                                          s_idx, ec->c_false, CORE_OP_SHR, ec->c_zero);
            mir_value_t *src_a = pool_alloc(ec, nw);
            for (uint32_t w = 0; w < nw; w++)
               src_a[w] = w < sv.nwords ? sv.a[w] : ec->c_zero;
            eval_t nsh = emit_shift_plane(ec, src_a, width, nw,
                                          neg_idx, ec->c_false, CORE_OP_SHL, ec->c_zero);
            eval_t res = alloc_eval(ec, width);
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = word_mask(width, w);
               mir_value_t pv = u64_mask(ec, w < sv.nwords ? psh.a[w] : ec->c_zero, wm);
               mir_value_t nv = u64_mask(ec, nsh.a[w], wm);
               res.a[w] = u64_sel(ec, pos_ok, pv, u64_sel(ec, neg_ok, nv, ec->c_zero));
            }
            return res;
         }

         mir_value_t idx_def = mir_build_not(ec->mu, u64_nz(ec, eval_or_b(ec, &iv)));
         mir_value_t pos_valid = mir_build_and(ec->mu, pos_ok, idx_def);
         mir_value_t neg_valid = mir_build_and(ec->mu, neg_ok, idx_def);

         eval_t psa = emit_shift_plane(ec, sv.a, sv.width, sv.nwords,
                                       s_idx, ec->c_false, CORE_OP_SHR, ec->c_zero);
         eval_t psb = emit_shift_plane(ec, sv.b, sv.width, sv.nwords,
                                       s_idx, ec->c_false, CORE_OP_SHR, ec->c_zero);

         mir_value_t *nsrc_a = pool_alloc(ec, nw);
         mir_value_t *nsrc_b = pool_alloc(ec, nw);
         for (uint32_t w = 0; w < nw; w++) {
            nsrc_a[w] = w < sv.nwords ? sv.a[w] : ec->c_zero;
            nsrc_b[w] = w < sv.nwords ? sv.b[w] : ec->c_zero;
         }
         eval_t nsa = emit_shift_plane(ec, nsrc_a, width, nw,
                                       neg_idx, ec->c_false, CORE_OP_SHL, ec->c_zero);
         eval_t nsb = emit_shift_plane(ec, nsrc_b, width, nw,
                                       neg_idx, ec->c_false, CORE_OP_SHL, ec->c_zero);

         mir_value_t rem_bits = u64_sub(ec, u64_const(ec, sv.width), s_idx);
         mir_value_t hi_lim = u64_add(ec, neg_idx, u64_const(ec, sv.width));
         eval_t res = alloc_eval(ec, width);
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = word_mask(width, w);
            mir_value_t wm_v = u64_const(ec, wm);
            mir_value_t pva = u64_mask(ec, w < sv.nwords ? psa.a[w] : ec->c_zero, wm);
            mir_value_t pvb = u64_mask(ec, w < sv.nwords ? psb.a[w] : ec->c_zero, wm);
            mir_value_t nva = u64_mask(ec, nsa.a[w], wm);
            mir_value_t nvb = u64_mask(ec, nsb.a[w], wm);

            if (!oob_zero) {
               const uint32_t base_b = w * 64u;
               // Positive branch high OOB: bits >= rem_bits
               mir_value_t p_all_in = u64_ult(ec, u64_const(ec, base_b + 63u), rem_bits);
               mir_value_t p_all_oob = mir_build_not(
                  ec->mu, u64_ult(ec, u64_const(ec, base_b), rem_bits));
               mir_value_t p_in_w = u64_sub(ec, rem_bits, u64_const(ec, base_b));
               mir_value_t p_part = u64_mask(ec, u64_shl(ec, ec->c_all1, p_in_w), wm);
               mir_value_t p_oob = u64_sel(ec, p_all_in, ec->c_zero,
                                           u64_sel(ec, p_all_oob, wm_v, p_part));
               pva = u64_or(ec, pva, p_oob);
               pvb = u64_or(ec, pvb, p_oob);

               // Negative branch low OOB (bits < neg_idx) + high OOB (bits >= hi_lim)
               mir_value_t lo_none = mir_build_not(
                  ec->mu, u64_ult(ec, u64_const(ec, base_b), neg_idx));
               mir_value_t lo_all = u64_ult(ec, u64_const(ec, base_b + 63u), neg_idx);
               mir_value_t lo_k = u64_sub(ec, neg_idx, u64_const(ec, base_b));
               mir_value_t lo_part = u64_mask(
                  ec, u64_sub(ec, u64_shl(ec, ec->c_one, lo_k), ec->c_one), wm);
               mir_value_t lo_oob = u64_sel(ec, lo_none, ec->c_zero,
                                            u64_sel(ec, lo_all, wm_v, lo_part));

               mir_value_t hi_in = u64_ult(ec, u64_const(ec, base_b + 63u), hi_lim);
               mir_value_t hi_all = mir_build_not(
                  ec->mu, u64_ult(ec, u64_const(ec, base_b), hi_lim));
               mir_value_t hi_k = u64_sub(ec, hi_lim, u64_const(ec, base_b));
               mir_value_t hi_part = u64_mask(ec, u64_shl(ec, ec->c_all1, hi_k), wm);
               mir_value_t hi_oob = u64_sel(ec, hi_in, ec->c_zero,
                                            u64_sel(ec, hi_all, wm_v, hi_part));

               mir_value_t n_oob = u64_or(ec, lo_oob, hi_oob);
               nva = u64_or(ec, nva, n_oob);
               nvb = u64_or(ec, nvb, n_oob);
            }
            mir_value_t inv_v = oob_zero ? ec->c_zero : wm_v;
            res.a[w] = u64_sel(ec, pos_valid, pva,
                               u64_sel(ec, neg_valid, nva, inv_v));
            res.b[w] = u64_sel(ec, pos_valid, pvb,
                               u64_sel(ec, neg_valid, nvb, inv_v));
         }
         return res;
      }

   case CORE_OP_CONCAT:
      {
         const int32_t *args = ec->r->arg_pool.items + v->arg_off;
         eval_t res = alloc_eval(ec, width);
         for (uint32_t w = 0; w < nw; w++) {
            res.a[w] = ec->c_zero;
            if (ec->is_4s) res.b[w] = ec->c_zero;
         }

         uint32_t bit_pos = 0;
         for (int k = (int)v->nargs - 1; k >= 0; k--) {
            eval_t ev = get_vert_val(ec, args[k]);
            res.is_x = or_bool(ec, res.is_x, ev.is_x);
            const uint32_t dw = bit_pos / 64u;
            const uint32_t db = bit_pos & 63u;
            for (uint32_t j = 0; j < ev.nwords && dw + j < nw; j++) {
               mir_value_t pa = (db == 0) ? ev.a[j] : u64_shl(ec, ev.a[j], u64_const(ec, db));
               res.a[dw + j] = u64_or(ec, res.a[dw + j], pa);
               if (ec->is_4s) {
                  mir_value_t pb = (db == 0) ? ev.b[j] : u64_shl(ec, ev.b[j], u64_const(ec, db));
                  res.b[dw + j] = u64_or(ec, res.b[dw + j], pb);
               }
               if (db != 0 && dw + j + 1u < nw && j * 64u + (64u - db) < ev.width) {
                  mir_value_t rsh = u64_const(ec, 64u - db);
                  res.a[dw + j + 1u] = u64_or(ec, res.a[dw + j + 1u], u64_shr(ec, ev.a[j], rsh));
                  if (ec->is_4s)
                     res.b[dw + j + 1u] = u64_or(ec, res.b[dw + j + 1u], u64_shr(ec, ev.b[j], rsh));
               }
            }
            bit_pos += ev.width;
         }
         res.a[nw - 1] = u64_mask(ec, res.a[nw - 1], word_mask(width, nw - 1));
         if (ec->is_4s)
            res.b[nw - 1] = u64_mask(ec, res.b[nw - 1], word_mask(width, nw - 1));
         return res;
      }

   case CORE_OP_PART_INSERT:
      {
         eval_t bv = get_vert_val(ec, v->a);
         eval_t vv = get_vert_val(ec, v->b);
         const uint32_t lo = v->bit_lo;
         const uint32_t ins_w = v->ins_width;
         eval_t res = alloc_eval(ec, width);
         res.is_x = or_bool(ec, bv.is_x, vv.is_x);

         for (uint32_t w = 0; w < nw; w++) {
            const uint32_t w_lo = w * 64u;
            const uint32_t w_hi = w_lo + 64u;
            if (lo + ins_w <= w_lo || lo >= w_hi) {
               res.a[w] = bv.a[w];
               if (ec->is_4s) res.b[w] = bv.b[w];
               continue;
            }
            const uint32_t ov_lo = MAX(lo, w_lo);
            const uint32_t ov_hi = MIN(lo + ins_w, w_hi);
            const uint32_t ov_bits = ov_hi - ov_lo;
            const uint32_t dst_sh = ov_lo - w_lo;
            const uint64_t clr_m = ~(width_mask64(ov_bits) << dst_sh);

            // Extract [ov_lo - lo .. ov_lo - lo + ov_bits) from vv
            const uint32_t src_b = ov_lo - lo;
            const uint32_t sw = src_b / 64u;
            const uint32_t sb = src_b & 63u;
            mir_value_t ia = (sb == 0) ? vv.a[sw] : u64_shr(ec, vv.a[sw], u64_const(ec, sb));
            mir_value_t ib = ec->c_zero;
            if (ec->is_4s)
               ib = (sb == 0) ? vv.b[sw] : u64_shr(ec, vv.b[sw], u64_const(ec, sb));
            if (sb != 0 && sw + 1u < vv.nwords && (64u - sb) < ov_bits) {
               mir_value_t rsh = u64_const(ec, 64u - sb);
               ia = u64_or(ec, ia, u64_shl(ec, vv.a[sw + 1u], rsh));
               if (ec->is_4s)
                  ib = u64_or(ec, ib, u64_shl(ec, vv.b[sw + 1u], rsh));
            }
            ia = u64_mask(ec, ia, width_mask64(ov_bits));
            if (dst_sh != 0)
               ia = u64_shl(ec, ia, u64_const(ec, dst_sh));
            res.a[w] = u64_mask(ec, u64_or(ec, u64_mask(ec, bv.a[w], clr_m), ia),
                                word_mask(width, w));
            if (ec->is_4s) {
               ib = u64_mask(ec, ib, width_mask64(ov_bits));
               if (dst_sh != 0)
                  ib = u64_shl(ec, ib, u64_const(ec, dst_sh));
               res.b[w] = u64_mask(ec, u64_or(ec, u64_mask(ec, bv.b[w], clr_m), ib),
                                   word_mask(width, w));
            }
         }
         return res;
      }

   case CORE_OP_DYN_INSERT:
      {
         const int32_t *args = ec->r->arg_pool.items + v->arg_off;
         eval_t bv = get_vert_val(ec, args[0]);
         eval_t iv = get_vert_val(ec, args[1]);
         eval_t vv = get_vert_val(ec, args[2]);
         const uint32_t ins_w = v->ins_width;

         mir_value_t s_idx = (iv.width < 64u)
            ? u64_sext_from(ec, iv.a[0], iv.width) : iv.a[0];
         mir_value_t is_neg = u64_nz(ec, u64_and(ec, s_idx,
                                                 u64_const(ec, UINT64_C(1) << 63)));
         mir_value_t hi_ok = ec->c_true;
         if (iv.nwords > 1) {
            mir_value_t hi_diff = ec->c_zero;
            for (uint32_t i = 1; i < iv.nwords; i++) {
               mir_value_t exp = u64_sel(
                  ec, is_neg, u64_const(ec, word_mask(iv.width, i)), ec->c_zero);
               hi_diff = u64_or(ec, hi_diff, u64_xor(ec, iv.a[i], exp));
            }
            hi_ok = mir_build_not(ec->mu, u64_nz(ec, hi_diff));
         }
         mir_value_t neg_idx = u64_sub(ec, ec->c_zero, s_idx);
         mir_value_t idx_def = ec->is_4s
            ? mir_build_not(ec->mu, u64_nz(ec, eval_or_b(ec, &iv))) : ec->c_true;
         mir_value_t pos_ok = mir_build_and(
            ec->mu, idx_def,
            mir_build_and(ec->mu,
                          mir_build_and(ec->mu, hi_ok, mir_build_not(ec->mu, is_neg)),
                          u64_ult(ec, s_idx, u64_const(ec, width))));
         mir_value_t neg_ok = mir_build_and(
            ec->mu, idx_def,
            mir_build_and(ec->mu,
                          mir_build_and(ec->mu, hi_ok, is_neg),
                          u64_ult(ec, neg_idx, u64_const(ec, ins_w))));

         // Build max(width, ins_w)-wide mask and val so right-shift by neg_idx retains high ins bits
         const uint32_t sw = MAX(width, ins_w);
         const uint32_t snw = core_nwords(sw);
         mir_value_t *m_src = pool_alloc(ec, snw);
         mir_value_t *va_src = pool_alloc(ec, snw);
         mir_value_t *vb_src = ec->is_4s ? pool_alloc(ec, snw) : NULL;
         for (uint32_t i = 0; i < snw; i++) {
            const uint32_t lo_b = i * 64u;
            uint64_t im = 0;
            if (lo_b < ins_w)
               im = (ins_w - lo_b >= 64u) ? UINT64_MAX : width_mask64(ins_w - lo_b);
            m_src[i] = u64_const(ec, im);
            va_src[i] = i < vv.nwords ? u64_mask(ec, vv.a[i], im) : ec->c_zero;
            if (ec->is_4s)
               vb_src[i] = i < vv.nwords ? u64_mask(ec, vv.b[i], im) : ec->c_zero;
         }

         eval_t pm_sh = emit_shift_plane(ec, m_src, width, nw, s_idx, ec->c_false,
                                         CORE_OP_SHL, ec->c_zero);
         eval_t pva_sh = emit_shift_plane(ec, va_src, width, nw, s_idx, ec->c_false,
                                          CORE_OP_SHL, ec->c_zero);
         eval_t pvb_sh = ec->is_4s
            ? emit_shift_plane(ec, vb_src, width, nw, s_idx, ec->c_false,
                               CORE_OP_SHL, ec->c_zero)
            : (eval_t){};

         eval_t nm_sh = emit_shift_plane(ec, m_src, sw, snw, neg_idx, ec->c_false,
                                         CORE_OP_SHR, ec->c_zero);
         eval_t nva_sh = emit_shift_plane(ec, va_src, sw, snw, neg_idx, ec->c_false,
                                          CORE_OP_SHR, ec->c_zero);
         eval_t nvb_sh = ec->is_4s
            ? emit_shift_plane(ec, vb_src, sw, snw, neg_idx, ec->c_false,
                               CORE_OP_SHR, ec->c_zero)
            : (eval_t){};

         eval_t res = alloc_eval(ec, width);
         if (!ec->is_4s)
            res.is_x = or_bool(ec, or_bool(ec, bv.is_x, vv.is_x), iv.is_x);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            mir_value_t pm = u64_mask(ec, pm_sh.a[i], wm);
            mir_value_t nm = u64_mask(ec, nm_sh.a[i], wm);
            mir_value_t m = u64_sel(ec, pos_ok, pm, u64_sel(ec, neg_ok, nm, ec->c_zero));
            mir_value_t keep = u64_not(ec, m);
            mir_value_t va = u64_sel(ec, pos_ok, pva_sh.a[i], nva_sh.a[i]);
            res.a[i] = u64_mask(ec, u64_or(ec, u64_and(ec, bv.a[i], keep),
                                           u64_and(ec, va, m)), wm);
            if (ec->is_4s) {
               mir_value_t vb = u64_sel(ec, pos_ok, pvb_sh.a[i], nvb_sh.a[i]);
               res.b[i] = u64_mask(ec, u64_or(ec, u64_and(ec, bv.b[i], keep),
                                              u64_and(ec, vb, m)), wm);
            }
         }
         return res;
      }

   default:
      fatal_trace("svcore emit: unexpected op %s", core_op_name(v->op));
   }
}

////////////////////////////////////////////////////////////////////////////////
// MIR Unit Boilerplate & Finalisation

static void begin_unit(emit_ctx_t *ec, ident_t sym, bool is_4s, bool has_next)
{
   mir_unit_t *mu = mir_unit_new(ec->mc, sym, tree_to_object(ec->r->root_block),
                                 MIR_UNIT_FUNCTION, NULL);
   ec->mu = mu;
   ec->is_4s = is_4s;
   ec->track_changed = false;
   ec->cur_part_id = -1;
   ec->defer_stores = false;
   ec->cur_gen++;

   ec->t_offset = mir_offset_type(mu);
   ec->t_bool   = mir_bool_type(mu);
   ec->t_u8     = mir_int_type(mu, 0, UINT8_MAX);
   ec->t_u16    = mir_int_type(mu, 0, UINT16_MAX);
   ec->t_u32    = mir_int_type(mu, 0, UINT32_MAX);
   ec->t_word   = mir_int_type(mu, INT64_MIN, INT64_MAX);
   ec->t_u64    = mir_vec2_type(mu, 64, false);
   ec->t_s64    = mir_vec2_type(mu, 64, true);
   ec->t_u64p   = mir_pointer_type(mu, ec->t_u64);
   ec->t_u64pp  = mir_pointer_type(mu, ec->t_u64p);

   mir_set_result(mu, ec->t_offset);

   ec->p_state_a = mir_add_param(mu, ec->t_u64p, MIR_NULL_STAMP, ident_new("state_a"));
   ec->p_state_b = is_4s
      ? mir_add_param(mu, ec->t_u64p, MIR_NULL_STAMP, ident_new("state_b"))
      : MIR_NULL_VALUE;
   ec->p_next_a = has_next
      ? mir_add_param(mu, ec->t_u64p, MIR_NULL_STAMP, ident_new("next_a"))
      : MIR_NULL_VALUE;
   ec->p_next_b = (has_next && is_4s)
      ? mir_add_param(mu, ec->t_u64p, MIR_NULL_STAMP, ident_new("next_b"))
      : MIR_NULL_VALUE;
   ec->p_mem_a = mir_add_param(mu, ec->t_u64pp, MIR_NULL_STAMP, ident_new("mem_a"));
   ec->p_mem_b = mir_add_param(mu, ec->t_u64pp, MIR_NULL_STAMP, ident_new("mem_b"));
   ec->p_mem_clean = !is_4s
      ? mir_add_param(mu, ec->t_u64pp, MIR_NULL_STAMP, ident_new("mem_clean"))
      : MIR_NULL_VALUE;
   ec->cur_guarded_slots = NULL;
   ec->cur_guarded_count = 0;
   ec->unit_wdirty = ec->wave_dirty && !ec->norm && !has_next;
   ec->p_wdirty_bmap = ec->unit_wdirty
      ? mir_add_param(mu, ec->t_u64p, MIR_NULL_STAMP, ident_new("wdirty_bmap"))
      : MIR_NULL_VALUE;
   ec->p_wdirty_list = ec->unit_wdirty
      ? mir_add_param(mu, mir_pointer_type(mu, ec->t_u32),
                      MIR_NULL_STAMP, ident_new("wdirty_list"))
      : MIR_NULL_VALUE;
   ec->p_smap  = (!ec->norm && ec->use_smap)
      ? mir_add_param(mu, mir_pointer_type(mu, ec->t_u32),
                      MIR_NULL_STAMP, ident_new("smap"))
      : MIR_NULL_VALUE;

   ec->c_zero  = mir_const_vec(mu, ec->t_u64, 0, 0);
   ec->c_one   = mir_const_vec(mu, ec->t_u64, 1, 0);
   ec->c_all1  = mir_const_vec(mu, ec->t_u64, UINT64_MAX, 0);
   ec->c_false = mir_const(mu, ec->t_bool, 0);
   ec->c_true  = mir_const(mu, ec->t_bool, 1);

   ec->entry_bb        = mir_get_block(mu, 0);
   ec->bail_block      = MIR_NULL_BLOCK;
   ec->in_branch_depth = 0;
   ec->any_out_b    = ec->c_zero;
   ec->any_chg      = ec->c_zero;
   ec->any_b_chg    = ec->c_zero;
   ec->n_chg_groups = 0;
   for (uint32_t g = 0; g < CORE_MAX_CHG_GROUPS; g++)
      ec->chg_grp[g] = ec->c_zero;
}

static mir_value_t pack_chg_groups_u64(emit_ctx_t *ec)
{
   mir_value_t grp_mask = ec->c_zero;
   for (uint32_t g = 0; g < ec->n_chg_groups; g++) {
      if (mir_equals(ec->chg_grp[g], ec->c_zero))
         continue;
      mir_value_t nz = u64_nz(ec, ec->chg_grp[g]);
      mir_value_t bit = mir_build_select(ec->mu, ec->t_u64, nz,
                                         u64_const(ec, UINT64_C(1) << (3u + g)),
                                         ec->c_zero);
      grp_mask = u64_or(ec, grp_mask, bit);
   }
   mir_value_t any_g = u64_nz(ec, grp_mask);
   mir_value_t bit1 = mir_build_select(ec->mu, ec->t_u64, any_g,
                                       u64_const(ec, 2), ec->c_zero);
   return u64_or(ec, grp_mask, bit1);
}


typedef struct {
   uint8_t  digest[32];
   uint32_t nodes;
} census_rec_t;

static A(census_rec_t) census_exact = AINIT;
static A(census_rec_t) census_norm = AINIT;

static void census_note(emit_ctx_t *ec, uint32_t nnodes)
{
   census_rec_t r = { .nodes = nnodes };
   bool has_loci;
   if (!mir_unit_cache_hash_loci(ec->mu, r.digest, NULL, NULL, &has_loci))
      return;
   if (ec->norm)
      APUSH(census_norm, r);
   else
      APUSH(census_exact, r);
}

static int census_cmp(const void *a, const void *b)
{
   return memcmp(((const census_rec_t *)a)->digest,
                 ((const census_rec_t *)b)->digest, 32);
}

static unsigned census_report(const char *what, census_rec_t *v, unsigned n)
{
   qsort(v, n, sizeof(census_rec_t), census_cmp);
   unsigned distinct = 0;
   uint64_t nodes = 0, dnodes = 0;
   for (unsigned i = 0; i < n; i++) {
      nodes += v[i].nodes;
      if (i == 0 || memcmp(v[i].digest, v[i - 1].digest, 32) != 0) {
         distinct++;
         dnodes += v[i].nodes;
      }
   }
   printf("SVCORE-CENSUS: %s units=%u distinct=%u (%.1f%%) nodes=%"PRIu64
          " distinct_nodes=%"PRIu64" (%.1f%%)\n", what, n, distinct,
          n ? 100.0 * distinct / n : 0.0, nodes, dnodes,
          nodes ? 100.0 * (double)dnodes / (double)nodes : 0.0);
   return distinct;
}

typedef enum {
   SHAPE_COMB  = 0,
   SHAPE_LATCH = 1,
   SHAPE_FF    = 2,
   SHAPE_MW    = 3,
   SHAPE_ARST  = 4,
} emit_shape_kind_t;

typedef struct {
   uint8_t  digest[32];
   uint8_t  kind;
   uint8_t  is_4s;
   ident_t  sym;
} shape_dedup_entry_t;

struct _shape_dedup {
   shape_dedup_entry_t *slots;
   uint32_t             cap;
   uint32_t             count;
};

static uint32_t shape_dedup_hash(uint8_t kind, uint8_t is_4s, const uint8_t d[32])
{
   uint64_t h;
   memcpy(&h, d, sizeof(h));
   h ^= ((uint64_t)kind << 56) ^ ((uint64_t)is_4s << 48);
   h *= UINT64_C(0x9e3779b97f4a7c15);
   return (uint32_t)(h ^ (h >> 32));
}

static ident_t shape_dedup_lookup_or_insert(shape_dedup_t *sd, uint8_t kind,
                                            uint8_t is_4s, const uint8_t d[32],
                                            ident_t cand_sym, bool *was_hit)
{
   if (sd->count * 2u >= sd->cap) {
      const uint32_t ncap = MAX(256u, sd->cap * 2u);
      shape_dedup_entry_t *ns = xcalloc_array(ncap, sizeof(shape_dedup_entry_t));
      for (uint32_t i = 0; i < sd->cap; i++) {
         if (sd->slots[i].sym == NULL)
            continue;
         uint32_t h = shape_dedup_hash(sd->slots[i].kind, sd->slots[i].is_4s,
                                       sd->slots[i].digest) & (ncap - 1u);
         while (ns[h].sym != NULL)
            h = (h + 1u) & (ncap - 1u);
         ns[h] = sd->slots[i];
      }
      free(sd->slots);
      sd->slots = ns;
      sd->cap = ncap;
   }
   uint32_t h = shape_dedup_hash(kind, is_4s, d) & (sd->cap - 1u);
   while (sd->slots[h].sym != NULL) {
      if (sd->slots[h].kind == kind && sd->slots[h].is_4s == is_4s
          && memcmp(sd->slots[h].digest, d, 32) == 0) {
         *was_hit = true;
         return sd->slots[h].sym;
      }
      h = (h + 1u) & (sd->cap - 1u);
   }
   memcpy(sd->slots[h].digest, d, 32);
   sd->slots[h].kind = kind;
   sd->slots[h].is_4s = is_4s;
   sd->slots[h].sym = cand_sym;
   sd->count++;
   *was_hit = false;
   return cand_sym;
}

typedef struct _commit_worker_arg commit_worker_arg_t;

typedef struct {
   mir_unit_t *mu;
   ident_t    *sym_out;
   ident_t     cand_sym;
   uint8_t     digest[32];
   uint8_t     kind_flags;
   bool        use_smap;
   bool        hash_ok;
   bool        has_loci;
   bool        is_4s;
   bool        done;
} commit_job_t;

struct _commit_pool {
   emit_ctx_t    *ec;
   commit_job_t  *jobs;
   unsigned       cap;
   unsigned       produced;
   unsigned       consumed;
   unsigned       applied;
   unsigned       nworkers;
   nvc_lock_t     mtx;
   bool           done;
   bool           active;
   nvc_thread_t **threads;
   commit_worker_arg_t *wargs;
   uint32_t       shared;
   uint32_t       emitted;
};

struct _commit_worker_arg {
   commit_pool_t *pool;
   unsigned       id;
};

static void commit_worker_process(commit_job_t *job)
{
   mir_optimise(job->mu, MIR_PASS_O0);
   if (job->use_smap)
      job->hash_ok = mir_unit_cache_hash_loci(
         job->mu, job->digest, NULL, NULL, &job->has_loci);
   store_release(&job->done, true);
}

static void *commit_worker_entry(void *arg)
{
   commit_worker_arg_t *wa = arg;
   commit_pool_t *p = wa->pool;

   for (;;) {
      nvc_lock(&p->mtx);
      if (p->consumed < p->produced) {
         const unsigned idx = p->consumed++;
         nvc_unlock(&p->mtx);
         commit_worker_process(&(p->jobs[idx]));
         continue;
      }
      const bool done = p->done;
      nvc_unlock(&p->mtx);
      if (done)
         break;
      thread_sleep(50);
   }

   return NULL;
}

static void commit_pool_start(commit_pool_t *p, emit_ctx_t *ec,
                              unsigned max_jobs)
{
   memset(p, 0, sizeof(*p));
   p->ec = ec;
   p->cap = MAX(max_jobs, 1u);
   p->jobs = xcalloc_array(p->cap, sizeof(commit_job_t));
   ec->cpool = p;

   const int lt = opt_get_int(OPT_LOWER_THREADS);
   const bool verbose = opt_get_str(OPT_LOWER_VERBOSE) != NULL
      || opt_get_str(OPT_CFG_VERBOSE) != NULL
      || opt_get_str(OPT_RA_VERBOSE) != NULL;
   if (lt <= 1 || verbose || ec->census || opt_get_int(OPT_UNIT_TEST)
       || max_jobs < 2)
      return;

   p->nworkers = (unsigned)MIN(4, lt - 1);
   if (p->nworkers == 0)
      return;

   p->wargs = xcalloc_array(p->nworkers, sizeof(commit_worker_arg_t));
   p->threads = xcalloc_array(p->nworkers, sizeof(nvc_thread_t *));
   for (unsigned i = 0; i < p->nworkers; i++) {
      p->wargs[i].pool = p;
      p->wargs[i].id = i;
      p->threads[i] = thread_create(commit_worker_entry, &p->wargs[i],
                                    "svcore-emit-%u", i);
   }
   p->active = true;
}

static void commit_pool_apply(commit_pool_t *p, emit_ctx_t *ec,
                              commit_job_t *job)
{
   if (job->use_smap && job->hash_ok) {
      bool shared = false;
      ident_t canon = shape_dedup_lookup_or_insert(
         ec->dedup, job->kind_flags, job->is_4s ? 1u : 0u,
         job->digest, job->cand_sym, &shared);
      if (shared) {
         mir_unit_discard(job->mu);
         if (job->sym_out != NULL)
            *(job->sym_out) = canon;
         p->shared++;
      }
      else {
         mir_unit_set_precomputed_hash(job->mu, job->digest, job->has_loci);
         mir_put_unit(ec->mc, job->mu);
         p->emitted++;
      }
   }
   else {
      mir_put_unit(ec->mc, job->mu);
      p->emitted++;
   }
   job->mu = NULL;
}

static void commit_trim_heap(void)
{
#ifdef __GLIBC__
   malloc_trim(0);
#endif
}

static void commit_pool_drain(commit_pool_t *p, emit_ctx_t *ec)
{
   while (p->applied < p->produced) {
      commit_job_t *job = &(p->jobs[p->applied]);
      if (!load_acquire(&job->done))
         break;
      commit_pool_apply(p, ec, job);
      p->applied++;
   }
}

static void commit_pool_enqueue(commit_pool_t *p, emit_ctx_t *ec,
                                mir_unit_t *mu)
{
   mir_unit_shrink(mu);

   if (ec->cur_smap_out != NULL && ec->smap_vals.count > 0) {
      ec->cur_smap_out->count = 0;
      for (unsigned i = 0; i < ec->smap_vals.count; i++)
         APUSH(*(ec->cur_smap_out), ec->smap_vals.items[i]);
   }
   if (ec->rank_n > 0) {
      ec->rank_n = 0;
      memset(ec->rank_val, 0, (size_t)ec->rank_cap * sizeof(uint32_t));
   }
   ec->smap_vals.count = 0;
   ec->smap_off_val.count = 0;
   ec->smap_off_bb.count = 0;
   ec->smap_off_dom.count = 0;

   commit_job_t job = {
      .mu         = mu,
      .sym_out    = ec->cur_sym_out,
      .cand_sym   = ec->cur_sym_out != NULL ? *(ec->cur_sym_out) : NULL,
      .kind_flags = (uint8_t)(ec->cur_kind
                              | (ec->unit_wdirty ? 0x80u : 0u)),
      .use_smap   = ec->use_smap && ec->dedup != NULL
                    && ec->cur_sym_out != NULL,
      .is_4s      = ec->is_4s,
   };

   job.done = false;
   nvc_lock(&p->mtx);
   assert(p->produced < p->cap);
   p->jobs[p->produced++] = job;
   nvc_unlock(&p->mtx);

   commit_pool_drain(p, ec);
}

static void commit_pool_throttle(commit_pool_t *p, emit_ctx_t *ec)
{
   while (p->produced - p->applied > 32) {
      commit_pool_drain(p, ec);
      if (p->produced - p->applied > 32)
         thread_sleep(20);
   }
}

static void commit_pool_after_enqueue(emit_ctx_t *ec)
{
   if (ec->units_remaining > 0)
      ec->units_remaining--;
   if (ec->units_remaining > 0)
      commit_pool_throttle(ec->cpool, ec);
}

static void commit_pool_finish(commit_pool_t *p, emit_ctx_t *ec)
{
   if (p->active) {
      nvc_lock(&p->mtx);
      p->done = true;
      nvc_unlock(&p->mtx);
      for (unsigned i = 0; i < p->nworkers; i++)
         thread_join(p->threads[i]);
      free(p->threads);
      p->threads = NULL;
      free(p->wargs);
      p->wargs = NULL;
   }

   commit_pool_drain(p, ec);

   ec->shared_units += p->shared;
   ec->emitted_units += p->emitted;
   ec->cpool = NULL;
   free(p->jobs);
   p->jobs = NULL;
   if (p->active)
      commit_trim_heap();
}

static void commit_or_share_unit(emit_ctx_t *ec, mir_unit_t *mu, uint32_t nnodes)
{
   if (ec->census) {
      mir_optimise(mu, MIR_PASS_O0);
      mir_unit_shrink(mu);
      census_note(ec, nnodes);
   }
   if (ec->norm) {
      mir_unit_discard(mu);
      if (ec->rank_n > 0) {
         ec->rank_n = 0;
         memset(ec->rank_val, 0, (size_t)ec->rank_cap * sizeof(uint32_t));
      }
      ec->smap_vals.count = 0;
      ec->smap_off_val.count = 0;
      ec->smap_off_bb.count = 0;
      ec->smap_off_dom.count = 0;
      return;
   }

   // Optimise once before hashing so the digest used for shape sharing is
   // also the precomputed cache hash of the emitted unit (no double SHA-256)
   if (!ec->census) {
      mir_optimise(mu, MIR_PASS_O0);
      mir_unit_shrink(mu);
   }

   if (ec->use_smap && ec->dedup != NULL && ec->cur_sym_out != NULL) {
      uint8_t digest[32];
      bool has_loci = false;
      bool shared = false;
      if (mir_unit_cache_hash_loci(mu, digest, NULL, NULL, &has_loci)) {
         ident_t canon = shape_dedup_lookup_or_insert(
            ec->dedup, ec->cur_kind | (ec->unit_wdirty ? 0x80u : 0u),
            ec->is_4s ? 1u : 0u, digest,
            *(ec->cur_sym_out), &shared);
         if (shared) {
            mir_unit_discard(mu);
            *(ec->cur_sym_out) = canon;
            ec->shared_units++;
         }
         else {
            mir_unit_set_precomputed_hash(mu, digest, has_loci);
            mir_put_unit(ec->mc, mu);
            ec->emitted_units++;
         }
      }
      else {
         mir_put_unit(ec->mc, mu);
         ec->emitted_units++;
      }
      if (ec->cur_smap_out != NULL && ec->smap_vals.count > 0) {
         ec->cur_smap_out->count = 0;
         for (unsigned i = 0; i < ec->smap_vals.count; i++)
            APUSH(*(ec->cur_smap_out), ec->smap_vals.items[i]);
      }
      if (ec->rank_n > 0) {
         ec->rank_n = 0;
         memset(ec->rank_val, 0, (size_t)ec->rank_cap * sizeof(uint32_t));
      }
      ec->smap_vals.count = 0;
      ec->smap_off_val.count = 0;
      ec->smap_off_bb.count = 0;
      ec->smap_off_dom.count = 0;
   }
   else {
      mir_put_unit(ec->mc, mu);
      ec->emitted_units++;
   }
}

static uint32_t finish_unit(emit_ctx_t *ec)
{
   mir_unit_t *mu = ec->mu;

   if (!ec->is_4s) {
      if (ec->track_changed && ec->n_chg_groups > 0) {
         mir_value_t ret_u64 = pack_chg_groups_u64(ec);
         mir_build_return(mu, mir_build_cast(mu, ec->t_offset, ret_u64));
      }
      else if (ec->track_changed) {
         mir_value_t chg = u64_nz(ec, ec->any_chg);
         mir_value_t ret = mir_build_select(mu, ec->t_offset, chg,
                                            mir_const(mu, ec->t_offset, 2),
                                            mir_const(mu, ec->t_offset, 0));
         mir_build_return(mu, ret);
      }
      else {
         mir_build_return(mu, mir_const(mu, ec->t_offset, 0));
      }
      if (!mir_is_null(ec->bail_block)) {
         mir_set_cursor(mu, ec->bail_block, MIR_APPEND);
         mir_build_return(mu, mir_const(mu, ec->t_offset, 1));
      }
   }
   else {
      if (ec->track_changed && ec->n_chg_groups > 0) {
         mir_value_t ret_u64 = pack_chg_groups_u64(ec);
         mir_value_t has_x = u64_nz(ec, ec->any_out_b);
         ret_u64 = u64_or(ec, ret_u64,
                          mir_build_select(mu, ec->t_u64, has_x,
                                           ec->c_one, ec->c_zero));
         mir_value_t bchg = u64_nz(ec, ec->any_b_chg);
         ret_u64 = u64_or(ec, ret_u64,
                          mir_build_select(mu, ec->t_u64, bchg,
                                           u64_const(ec, 4), ec->c_zero));
         mir_build_return(mu, mir_build_cast(mu, ec->t_offset, ret_u64));
      }
      else {
         mir_value_t has_x = u64_nz(ec, ec->any_out_b);
         mir_value_t ret = mir_build_select(mu, ec->t_offset, has_x,
                                            mir_const(mu, ec->t_offset, 1),
                                            mir_const(mu, ec->t_offset, 0));
         if (ec->track_changed) {
            mir_value_t chg = u64_nz(ec, ec->any_chg);
            mir_value_t cbit = mir_build_select(mu, ec->t_offset, chg,
                                                mir_const(mu, ec->t_offset, 2),
                                                mir_const(mu, ec->t_offset, 0));
            ret = mir_build_add(mu, ec->t_offset, ret, cbit);
            mir_value_t bchg = u64_nz(ec, ec->any_b_chg);
            mir_value_t bbit = mir_build_select(mu, ec->t_offset, bchg,
                                                mir_const(mu, ec->t_offset, 4),
                                                mir_const(mu, ec->t_offset, 0));
            ret = mir_build_add(mu, ec->t_offset, ret, bbit);
         }
         mir_build_return(mu, ret);
      }
   }

   uint32_t nnodes = 0;
   const unsigned nb = mir_count_blocks(mu);
   for (unsigned b = 0; b < nb; b++)
      nnodes += mir_count_nodes(mu, mir_get_block(mu, b));

   if (ec->cpool != NULL && ec->cpool->active) {
      commit_pool_enqueue(ec->cpool, ec, mu);
      commit_pool_after_enqueue(ec);
      ec->mu = NULL;
      pool_reset(ec);
      return nnodes;
   }

   commit_or_share_unit(ec, mu, nnodes);
   ec->mu = NULL;
   pool_reset(ec);
   return nnodes;
}

static uint32_t finish_mw_unit(emit_ctx_t *ec, mir_value_t en_mask)
{
   mir_unit_t *mu = ec->mu;

   mir_build_return(mu, mir_build_cast(mu, ec->t_offset, en_mask));
   if (!ec->is_4s && !mir_is_null(ec->bail_block)) {
      mir_set_cursor(mu, ec->bail_block, MIR_APPEND);
      mir_build_return(mu, mir_const(mu, ec->t_offset, 1));
   }

   uint32_t nnodes = 0;
   const unsigned nb = mir_count_blocks(mu);
   for (unsigned b = 0; b < nb; b++)
      nnodes += mir_count_nodes(mu, mir_get_block(mu, b));

   if (ec->cpool != NULL && ec->cpool->active) {
      commit_pool_enqueue(ec->cpool, ec, mu);
      commit_pool_after_enqueue(ec);
      ec->mu = NULL;
      pool_reset(ec);
      return nnodes;
   }

   commit_or_share_unit(ec, mu, nnodes);
   ec->mu = NULL;
   pool_reset(ec);
   return nnodes;
}

////////////////////////////////////////////////////////////////////////////////
// Partition, Latch, FF Bank, Memwr Bank, Async-Reset Emitters

static void emit_comb_partition(emit_ctx_t *ec, core_comb_part_t *cp, bool is_4s)
{
   ident_t sym = ident_sprintf("%s.$svsim_core_comb_%u_%s",
                               istr(ec->r->root_name), cp->id,
                               is_4s ? "4s" : "2s");
   if (is_4s) {
      cp->sym_4s = sym;
      ec->cur_sym_out = &(cp->sym_4s);
      ec->cur_smap_out = &(cp->smap_4s);
   }
   else {
      cp->sym_2s = sym;
      ec->cur_sym_out = &(cp->sym_2s);
      ec->cur_smap_out = &(cp->smap_2s);
   }
   ec->cur_kind = SHAPE_COMB;

   begin_unit(ec, sym, is_4s, false);
   ec->track_changed = true;
   ec->cur_part_id = (int32_t)cp->id;

   if (!cp->is_scc) {
      if (cp->n_chg_groups > 0)
         ec->n_chg_groups = cp->n_chg_groups;
      else if (ec->s->step_gating_ok)
         ec->track_changed = is_4s;   // still track any_b_chg for _4s
      const bool defer_stores = !is_4s && cp->guarded_slots.count > 0;
      if (defer_stores) {
         ec->cur_guarded_slots = cp->guarded_slots.items;
         ec->cur_guarded_count = cp->guarded_slots.count;
      }
      // Straight-line acyclic combinational partition
      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         eval_t ev = emit_vert(ec, vid);
         ec->vcache[vid] = ev;
         ec->vgen[vid] = ec->cur_gen;

         if (!defer_stores) {
            const uint32_t vslot = ec->s->vert_slot[vid];
            if (vslot != CORE_NO_SLOT && ec->r->verts.items[vid].op != CORE_OP_NET_RD)
               store_eval_to_state(ec, vslot, &ev);
         }
      }

      if (defer_stores) {
         // Transactional all-or-nothing bail before writing any state_a slot
         mir_value_t any_x = MIR_NULL_VALUE;
         for (unsigned i = 0; i < cp->verts.count; i++) {
            const int32_t vid = cp->verts.items[i];
            const uint32_t vslot = ec->s->vert_slot[vid];
            if (vslot != CORE_NO_SLOT && ec->r->verts.items[vid].op != CORE_OP_NET_RD)
               any_x = or_bool(ec, any_x, ec->vcache[vid].is_x);
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t nid = cp->out_nets.items[i];
            const core_net_t *net = &(ec->r->nets.items[nid]);
            const uint32_t nslot = ec->s->net_slot[nid];
            const int32_t drv = resolve_comb_vert(ec->r, ec->s, net->driver_v);
            if (drv >= 0 && ec->s->vert_part[drv] == (int32_t)cp->id
                && ec->s->vert_slot[drv] == nslot
                && ec->r->verts.items[drv].op != CORE_OP_NET_RD)
               continue;
            eval_t ev = get_vert_val(ec, net->driver_v);
            any_x = or_bool(ec, any_x, ev.is_x);
         }
         emit_bail_if(ec, any_x);

         for (unsigned i = 0; i < cp->verts.count; i++) {
            const int32_t vid = cp->verts.items[i];
            const uint32_t vslot = ec->s->vert_slot[vid];
            if (vslot != CORE_NO_SLOT && ec->r->verts.items[vid].op != CORE_OP_NET_RD) {
               eval_t ev = ec->vcache[vid];
               ev.is_x = MIR_NULL_VALUE;
               store_eval_to_state(ec, vslot, &ev);
            }
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t nid = cp->out_nets.items[i];
            const core_net_t *net = &(ec->r->nets.items[nid]);
            const uint32_t nslot = ec->s->net_slot[nid];
            const int32_t drv = resolve_comb_vert(ec->r, ec->s, net->driver_v);
            if (drv >= 0 && ec->s->vert_part[drv] == (int32_t)cp->id
                && ec->s->vert_slot[drv] == nslot
                && ec->r->verts.items[drv].op != CORE_OP_NET_RD)
               continue;
            eval_t ev = get_vert_val(ec, net->driver_v);
            ev.is_x = MIR_NULL_VALUE;
            store_eval_to_state(ec, nslot, &ev);
         }
      }
      else {
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t nid = cp->out_nets.items[i];
            const core_net_t *net = &(ec->r->nets.items[nid]);
            const uint32_t nslot = ec->s->net_slot[nid];
            const int32_t drv = resolve_comb_vert(ec->r, ec->s, net->driver_v);
            // Skip if driver vertex already wrote directly to this exact slot
            if (drv >= 0 && ec->s->vert_part[drv] == (int32_t)cp->id
                && ec->s->vert_slot[drv] == nslot
                && ec->r->verts.items[drv].op != CORE_OP_NET_RD
                && (!net->is_two_state || ec->r->verts.items[drv].is_two_state))
               continue;
            eval_t ev = get_vert_val(ec, net->driver_v);
            if (net->is_two_state && is_4s)
               ev = coerce_eval_to_2s(ec, &ev);
            store_eval_to_state(ec, nslot, &ev);
         }
      }
      ec->cur_guarded_slots = NULL;
      ec->cur_guarded_count = 0;
   }
   else {
      // Small fixpoint comb SCC: bounded loop up to CORE_SCC_MAX_ITERS
      mir_value_t iter_var = mir_add_var(ec->mu, ec->t_offset, MIR_NULL_STAMP,
                                         ident_new("scc_iter"), MIR_VAR_TEMP);
      mir_build_store(ec->mu, iter_var, mir_const(ec->mu, ec->t_offset, 0));
      mir_value_t chg_var = mir_add_var(ec->mu, ec->t_u64, MIR_NULL_STAMP,
                                        ident_new("scc_chg"), MIR_VAR_TEMP);
      mir_build_store(ec->mu, chg_var, ec->c_zero);
      mir_value_t bchg_var = MIR_NULL_VALUE;
      if (is_4s) {
         bchg_var = mir_add_var(ec->mu, ec->t_u64, MIR_NULL_STAMP,
                                ident_new("scc_bchg"), MIR_VAR_TEMP);
         mir_build_store(ec->mu, bchg_var, ec->c_zero);
      }

      mir_block_t b_loop = mir_add_block(ec->mu);
      mir_block_t b_done = mir_add_block(ec->mu);
      mir_build_jump(ec->mu, b_loop);
      ec->in_branch_depth++;
      mir_set_cursor(ec->mu, b_loop, MIR_APPEND);

      // Fresh generation inside loop so feedback loads happen every iteration
      ec->cur_gen++;

      const uint32_t nscc = cp->scc_slots.count;
      mir_value_t *old_a = pool_alloc(ec, MAX(1u, nscc));
      mir_value_t *old_b = is_4s ? pool_alloc(ec, MAX(1u, nscc)) : NULL;
      for (uint32_t k = 0; k < nscc; k++) {
         const uint32_t sl = (uint32_t)cp->scc_slots.items[k];
         old_a[k] = load_word(ec, ec->p_state_a, sl);
         if (is_4s)
            old_b[k] = load_word(ec, ec->p_state_b, sl);
      }

      // Compute all vertices into SSA first (so _2s bails before mutating state!)
      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         eval_t ev = emit_vert(ec, vid);
         ec->vcache[vid] = ev;
         ec->vgen[vid] = ec->cur_gen;
      }

      if (!is_4s) {
         // Check all bail conditions BEFORE writing state_a
         mir_value_t any_x = MIR_NULL_VALUE;
         for (unsigned i = 0; i < cp->verts.count; i++) {
            const int32_t vid = cp->verts.items[i];
            if (ec->s->vert_slot[vid] != CORE_NO_SLOT
                && ec->r->verts.items[vid].op != CORE_OP_NET_RD)
               any_x = or_bool(ec, any_x, ec->vcache[vid].is_x);
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t nid = cp->out_nets.items[i];
            eval_t ev = get_vert_val(ec, ec->r->nets.items[nid].driver_v);
            any_x = or_bool(ec, any_x, ev.is_x);
         }
         emit_bail_if(ec, any_x);
      }

      // Store updated slots and accumulate any output change
      mir_value_t iter_chg = ec->c_zero;
      mir_value_t iter_bchg = ec->c_zero;
      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         const uint32_t vslot = ec->s->vert_slot[vid];
         if (vslot != CORE_NO_SLOT && ec->r->verts.items[vid].op != CORE_OP_NET_RD) {
            eval_t ev = ec->vcache[vid];
            for (uint32_t w = 0; w < ev.nwords; w++) {
               mir_value_t oa = load_word(ec, ec->p_state_a, vslot + w);
               mir_value_t wd = u64_xor(ec, oa, ev.a[w]);
               iter_chg = u64_or(ec, iter_chg, wd);
               store_word(ec, ec->p_state_a, vslot + w, ev.a[w]);
               if (is_4s) {
                  mir_value_t ob = load_word(ec, ec->p_state_b, vslot + w);
                  mir_value_t xb = u64_xor(ec, ob, ev.b[w]);
                  iter_bchg = u64_or(ec, iter_bchg, xb);
                  iter_chg = u64_or(ec, iter_chg, xb);
                  wd = u64_or(ec, wd, xb);
                  store_word(ec, ec->p_state_b, vslot + w, ev.b[w]);
               }
               emit_wdirty_mark(ec, vslot + w, wd);
            }
         }
      }
      for (unsigned i = 0; i < cp->out_nets.count; i++) {
         const int32_t nid = cp->out_nets.items[i];
         const core_net_t *net = &(ec->r->nets.items[nid]);
         const uint32_t nslot = ec->s->net_slot[nid];
         const int32_t drv = resolve_comb_vert(ec->r, ec->s, net->driver_v);
         if (drv >= 0 && ec->s->vert_part[drv] == (int32_t)cp->id
             && ec->s->vert_slot[drv] == nslot
             && ec->r->verts.items[drv].op != CORE_OP_NET_RD
             && (!net->is_two_state || ec->r->verts.items[drv].is_two_state))
            continue;
         eval_t ev = get_vert_val(ec, net->driver_v);
         if (net->is_two_state && is_4s)
            ev = coerce_eval_to_2s(ec, &ev);
         for (uint32_t w = 0; w < ev.nwords; w++) {
            mir_value_t oa = load_word(ec, ec->p_state_a, nslot + w);
            mir_value_t wd = u64_xor(ec, oa, ev.a[w]);
            iter_chg = u64_or(ec, iter_chg, wd);
            store_word(ec, ec->p_state_a, nslot + w, ev.a[w]);
            if (is_4s) {
               mir_value_t ob = load_word(ec, ec->p_state_b, nslot + w);
               mir_value_t xb = u64_xor(ec, ob, ev.b[w]);
               iter_bchg = u64_or(ec, iter_bchg, xb);
               iter_chg = u64_or(ec, iter_chg, xb);
               wd = u64_or(ec, wd, xb);
               store_word(ec, ec->p_state_b, nslot + w, ev.b[w]);
            }
            emit_wdirty_mark(ec, nslot + w, wd);
         }
      }
      mir_build_store(ec->mu, chg_var,
                      u64_or(ec, mir_build_load(ec->mu, chg_var), iter_chg));
      if (is_4s)
         mir_build_store(ec->mu, bchg_var,
                         u64_or(ec, mir_build_load(ec->mu, bchg_var), iter_bchg));

      // Check convergence across scc_slots
      mir_value_t diff = ec->c_zero;
      for (uint32_t k = 0; k < nscc; k++) {
         const uint32_t sl = (uint32_t)cp->scc_slots.items[k];
         diff = u64_or(ec, diff, u64_xor(ec, load_word(ec, ec->p_state_a, sl), old_a[k]));
         if (is_4s)
            diff = u64_or(ec, diff, u64_xor(ec, load_word(ec, ec->p_state_b, sl), old_b[k]));
      }
      mir_value_t changed = u64_nz(ec, diff);
      mir_value_t it = mir_build_load(ec->mu, iter_var);
      mir_value_t next_it = mir_build_add(ec->mu, ec->t_offset, it,
                                          mir_const(ec->mu, ec->t_offset, 1));
      mir_build_store(ec->mu, iter_var, next_it);
      mir_value_t keep = mir_build_and(
         ec->mu, changed,
         mir_build_cmp(ec->mu, MIR_CMP_LT, next_it,
                       mir_const(ec->mu, ec->t_offset, CORE_SCC_MAX_ITERS)));
      mir_build_cond(ec->mu, keep, b_loop, b_done);
      ec->in_branch_depth--;

      mir_set_cursor(ec->mu, b_done, MIR_APPEND);
      ec->any_chg = mir_build_load(ec->mu, chg_var);
      if (is_4s) {
         ec->any_b_chg = mir_build_load(ec->mu, bchg_var);
         // Check final state_b of all written slots
         for (unsigned i = 0; i < cp->verts.count; i++) {
            const int32_t vid = cp->verts.items[i];
            const uint32_t vslot = ec->s->vert_slot[vid];
            if (vslot != CORE_NO_SLOT && ec->r->verts.items[vid].op != CORE_OP_NET_RD) {
               const uint32_t nw = core_nwords(ec->r->verts.items[vid].width);
               for (uint32_t w = 0; w < nw; w++)
                  ec->any_out_b = u64_or(ec, ec->any_out_b,
                                         load_word(ec, ec->p_state_b, vslot + w));
            }
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t nid = cp->out_nets.items[i];
            const uint32_t nslot = ec->s->net_slot[nid];
            const uint32_t nw = core_nwords(ec->r->nets.items[nid].width);
            for (uint32_t w = 0; w < nw; w++)
               ec->any_out_b = u64_or(ec, ec->any_out_b,
                                      load_word(ec, ec->p_state_b, nslot + w));
         }
      }
   }

   const uint32_t nn = finish_unit(ec);
   if (is_4s) cp->mir_nodes_4s = nn;
   else       cp->mir_nodes_2s = nn;
}

static void emit_latch_step(emit_ctx_t *ec, core_latch_step_t *ls, bool is_4s)
{
   ident_t sym = ident_sprintf("%s.$svsim_core_latch_%u_%s",
                               istr(ec->r->root_name), ls->id,
                               is_4s ? "4s" : "2s");
   if (is_4s) {
      ls->sym_4s = sym;
      ec->cur_sym_out = &(ls->sym_4s);
      ec->cur_smap_out = &(ls->smap_4s);
   }
   else {
      ls->sym_2s = sym;
      ec->cur_sym_out = &(ls->sym_2s);
      ec->cur_smap_out = &(ls->smap_2s);
   }
   ec->cur_kind = SHAPE_LATCH;

   begin_unit(ec, sym, is_4s, false);
   ec->track_changed = true;

   for (unsigned i = 0; i < ls->latch_ids.count; i++) {
      const core_latch_t *lt = &(ec->r->latches.items[ls->latch_ids.items[i]]);
      const core_net_t *net = &(ec->r->nets.items[lt->net_id]);
      const uint32_t slot = ec->s->net_slot[lt->net_id];
      const uint32_t nw = core_nwords(net->width);

      eval_t en = get_vert_val(ec, lt->en_v);
      eval_t dv = get_vert_val(ec, lt->d_v);
      if (net->is_two_state && is_4s)
         dv = coerce_eval_to_2s(ec, &dv);
      mir_value_t en_true = eval_is_def1(ec, &en);

      if (!is_4s) {
         mir_value_t d_x = mir_is_null(dv.is_x)
            ? MIR_NULL_VALUE : mir_build_and(ec->mu, en_true, dv.is_x);
         emit_bail_if(ec, or_bool(ec, en.is_x, d_x));
      }

      for (uint32_t w = 0; w < nw; w++) {
         mir_value_t old_a = load_word(ec, ec->p_state_a, slot + w);
         mir_value_t new_a = u64_sel(ec, en_true, dv.a[w], old_a);
         mir_value_t wd = u64_xor(ec, old_a, new_a);
         ec->any_chg = u64_or(ec, ec->any_chg, wd);
         store_word(ec, ec->p_state_a, slot + w, new_a);
         if (is_4s) {
            mir_value_t old_b = load_word(ec, ec->p_state_b, slot + w);
            mir_value_t new_b = u64_sel(ec, en_true, dv.b[w], old_b);
            mir_value_t xb = u64_xor(ec, old_b, new_b);
            ec->any_b_chg = u64_or(ec, ec->any_b_chg, u64_and(ec, xb, new_b));
            ec->any_chg = u64_or(ec, ec->any_chg, xb);
            wd = u64_or(ec, wd, xb);
            store_word(ec, ec->p_state_b, slot + w, new_b);
            ec->any_out_b = u64_or(ec, ec->any_out_b, new_b);
         }
         emit_wdirty_mark(ec, slot + w, wd);
      }
   }

   const uint32_t nn = finish_unit(ec);
   if (is_4s) ls->mir_nodes_4s = nn;
   else       ls->mir_nodes_2s = nn;
}

static mir_value_t emit_rst_active(emit_ctx_t *ec, int32_t rst_net,
                                   uint32_t rst_bit, core_edge_t rst_edge)
{
   eval_t rv = get_net_val(ec, rst_net);
   const uint32_t rw = rst_bit / 64u;
   const uint32_t rb = rst_bit & 63u;
   mir_value_t ba = u64_and(ec, u64_shr(ec, rv.a[rw], u64_const(ec, rb)), ec->c_one);
   if (!ec->is_4s) {
      mir_value_t is1 = u64_nz(ec, ba);
      return rst_edge == CORE_EDGE_POS ? is1 : mir_build_not(ec->mu, is1);
   }
   mir_value_t bb = u64_and(ec, u64_shr(ec, rv.b[rw], u64_const(ec, rb)), ec->c_one);
   if (rst_edge == CORE_EDGE_POS) {
      // Active iff bit is definite 1: (a & ~b) != 0
      return u64_nz(ec, u64_and(ec, ba, u64_not(ec, bb)));
   }
   // Active iff bit is definite 0: (a | b) == 0
   return mir_build_not(ec->mu, u64_nz(ec, u64_or(ec, ba, bb)));
}

static void emit_ff_bank(emit_ctx_t *ec, core_ff_bank_t *bk, bool is_4s)
{
   ident_t sym = ident_sprintf("%s.$svsim_core_ffs_%u_%s",
                               istr(ec->r->root_name), bk->id,
                               is_4s ? "4s" : "2s");
   if (is_4s) {
      bk->sym_4s = sym;
      ec->cur_sym_out = &(bk->sym_4s);
      ec->cur_smap_out = &(bk->smap_4s);
   }
   else {
      bk->sym_2s = sym;
      ec->cur_sym_out = &(bk->sym_2s);
      ec->cur_smap_out = &(bk->smap_2s);
   }
   ec->cur_kind = SHAPE_FF;

   begin_unit(ec, sym, is_4s, true);
   bool track_ff_chg = false;
   if (!is_4s) {
      track_ff_chg = true;
      for (unsigned i = 0; i < bk->ff_ids.count; i++) {
         if (ec->r->ffs.items[bk->ff_ids.items[i]].en_v < 0) {
            track_ff_chg = false;
            break;
         }
      }
      ec->track_changed = track_ff_chg;
      ec->n_chg_groups = 0;
   }

   uint32_t next_pos = bk->next_off;
   for (unsigned i = 0; i < bk->ff_ids.count; i++) {
      const core_ff_t *ff = &(ec->r->ffs.items[bk->ff_ids.items[i]]);
      const core_net_t *net = &(ec->r->nets.items[ff->net_id]);
      const uint32_t slot = ec->s->net_slot[ff->net_id];
      const uint32_t nw = core_nwords(net->width);

      eval_t dv = get_vert_val(ec, ff->d_v);
      eval_t cur = alloc_eval(ec, net->width);
      mir_value_t *old_qa = track_ff_chg ? pool_alloc(ec, nw) : NULL;

      if (ff->en_v >= 0) {
         eval_t en = get_vert_val(ec, ff->en_v);
         mir_value_t en_t = eval_is_def1(ec, &en);
         if (!is_4s) {
            mir_value_t d_x = mir_is_null(dv.is_x)
               ? MIR_NULL_VALUE : mir_build_and(ec->mu, en_t, dv.is_x);
            cur.is_x = or_bool(ec, en.is_x, d_x);
         }
         for (uint32_t w = 0; w < nw; w++) {
            mir_value_t qa = load_word(ec, ec->p_state_a, slot + w);
            if (track_ff_chg) old_qa[w] = qa;
            cur.a[w] = u64_sel(ec, en_t, dv.a[w], qa);
            if (is_4s) {
               mir_value_t qb = load_word(ec, ec->p_state_b, slot + w);
               cur.b[w] = u64_sel(ec, en_t, dv.b[w], qb);
            }
         }
      }
      else {
         cur = dv;
      }

      if (ff->rst_net >= 0 && ff->rst_val_v >= 0 && !ff->rst_in_d) {
         mir_value_t rst_act = emit_rst_active(ec, ff->rst_net, ff->rst_bit,
                                               ff->rst_edge);
         eval_t rv = get_vert_val(ec, ff->rst_val_v);
         if (!is_4s) {
            if (!mir_is_null(rv.is_x) || !mir_is_null(cur.is_x)) {
               mir_value_t rx = mir_is_null(rv.is_x) ? ec->c_false : rv.is_x;
               mir_value_t cx = mir_is_null(cur.is_x) ? ec->c_false : cur.is_x;
               cur.is_x = mir_build_select(ec->mu, ec->t_bool, rst_act, rx, cx);
            }
         }
         for (uint32_t w = 0; w < nw; w++) {
            cur.a[w] = u64_sel(ec, rst_act, rv.a[w], cur.a[w]);
            if (is_4s)
               cur.b[w] = u64_sel(ec, rst_act, rv.b[w], cur.b[w]);
         }
      }

      if (!is_4s)
         emit_bail_if(ec, cur.is_x);
      else if (net->is_two_state)
         cur = coerce_eval_to_2s(ec, &cur);

      for (uint32_t w = 0; w < nw; w++) {
         store_word(ec, ec->p_next_a, next_pos + w, cur.a[w]);
         if (track_ff_chg) {
            ec->any_chg = u64_or(ec, ec->any_chg,
                                 u64_xor(ec, cur.a[w], old_qa[w]));
         }
         else if (is_4s) {
            store_word(ec, ec->p_next_b, next_pos + w, cur.b[w]);
            ec->any_out_b = u64_or(ec, ec->any_out_b, cur.b[w]);
         }
      }
      next_pos += nw;
   }
   if (!is_4s && !track_ff_chg) {
      ec->track_changed = true;
      ec->any_chg = ec->c_one;
   }
   assert(next_pos == bk->next_off + bk->nwords);

   const uint32_t nn = finish_unit(ec);
   if (is_4s) bk->mir_nodes_4s = nn;
   else       bk->mir_nodes_2s = nn;
}

static void emit_memwr_bank(emit_ctx_t *ec, core_memwr_bank_t *mb, bool is_4s)
{
   ident_t sym = ident_sprintf("%s.$svsim_core_mws_%u_%s",
                               istr(ec->r->root_name), mb->id,
                               is_4s ? "4s" : "2s");
   if (is_4s) {
      mb->sym_4s = sym;
      ec->cur_sym_out = &(mb->sym_4s);
      ec->cur_smap_out = &(mb->smap_4s);
   }
   else {
      mb->sym_2s = sym;
      ec->cur_sym_out = &(mb->sym_2s);
      ec->cur_smap_out = &(mb->smap_2s);
   }
   ec->cur_kind = SHAPE_MW;

   begin_unit(ec, sym, is_4s, true);

   const uint32_t nmw = mb->memwr_ids.count;
   const uint32_t stride = nmw > 0 ? ((nmw + 59u) / 60u) : 1u;
   mir_value_t en_mask = ec->c_zero;

   for (unsigned i = 0; i < nmw; i++) {
      const int32_t mi = mb->memwr_ids.items[i];
      const core_memwr_t *mw = &(ec->r->memwrs.items[mi]);
      const core_net_t *mem = &(ec->r->nets.items[mw->mem_id]);
      const uint32_t off = ec->s->memwr_next_off[mi];
      const uint32_t dnw = core_nwords(mw->bit_width);

      mir_value_t en_t = ec->c_true;
      mir_value_t en_x = MIR_NULL_VALUE;
      if (mw->en_v >= 0) {
         eval_t env = get_vert_val(ec, mw->en_v);
         en_t = eval_is_def1(ec, &env);
         en_x = env.is_x;
      }

      eval_t addr = get_vert_val(ec, mw->addr_v);
      eval_t data = get_vert_val(ec, mw->data_v);
      if (mem->is_two_state && is_4s)
         data = coerce_eval_to_2s(ec, &data);

      mir_value_t hi_or = ec->c_zero;
      for (uint32_t k = 1; k < addr.nwords; k++)
         hi_or = u64_or(ec, hi_or, addr.a[k]);
      mir_value_t addr_ok = mir_build_and(
         ec->mu,
         mir_build_not(ec->mu, u64_nz(ec, hi_or)),
         u64_ult(ec, addr.a[0], u64_const(ec, mem->mem_depth)));
      if (is_4s)
         addr_ok = mir_build_and(ec->mu, addr_ok,
                                 mir_build_not(ec->mu, u64_nz(ec, eval_or_b(ec, &addr))));

      mir_value_t valid = mir_build_and(ec->mu, en_t, addr_ok);

      if (!is_4s) {
         mir_value_t ax = mir_is_null(addr.is_x)
            ? MIR_NULL_VALUE : mir_build_and(ec->mu, en_t, addr.is_x);
         mir_value_t dx = mir_is_null(data.is_x)
            ? MIR_NULL_VALUE : mir_build_and(ec->mu, valid, data.is_x);
         emit_bail_if(ec, or_bool(ec, en_x, or_bool(ec, ax, dx)));
      }

      mir_value_t valid_u64 = bool_to_u64(ec, valid);
      const uint32_t chunk_bit = 1u + (i / stride);
      en_mask = u64_or(ec, en_mask,
                       u64_shl(ec, valid_u64, u64_const(ec, chunk_bit)));

      store_word(ec, ec->p_next_a, off + 0, valid_u64);
      store_word(ec, ec->p_next_a, off + 1, addr.a[0]);
      for (uint32_t w = 0; w < dnw; w++) {
         store_word(ec, ec->p_next_a, off + 2 + w, data.a[w]);
         if (is_4s)
            store_word(ec, ec->p_next_b, off + 2 + w, data.b[w]);
      }
   }

   const uint32_t nn = finish_mw_unit(ec, en_mask);
   if (is_4s) mb->mir_nodes_4s = nn;
   else       mb->mir_nodes_2s = nn;
}

static void emit_arst_bank(emit_ctx_t *ec, core_arst_bank_t *ab)
{
   ident_t sym = ident_sprintf("%s.$svsim_core_arst_%s%u_4s",
                               istr(ec->r->root_name),
                               ab->is_xedge ? "x_" : "", ab->id);
   ab->sym_4s = sym;
   ec->cur_sym_out = &(ab->sym_4s);
   ec->cur_smap_out = &(ab->smap_4s);
   ec->cur_kind = SHAPE_ARST;

   begin_unit(ec, sym, true, false);

   for (unsigned i = 0; i < ab->ff_ids.count; i++) {
      const core_ff_t *ff = &(ec->r->ffs.items[ab->ff_ids.items[i]]);
      const core_net_t *net = &(ec->r->nets.items[ff->net_id]);
      const uint32_t slot = ec->s->net_slot[ff->net_id];
      const int32_t val_v = ab->is_xedge ? ff->xedge_d_v : ff->rst_val_v;
      eval_t rv = get_vert_val(ec, val_v);
      if (net->is_two_state)
         rv = coerce_eval_to_2s(ec, &rv);
      store_eval_to_state(ec, slot, &rv);
   }

   ab->mir_nodes_4s = finish_unit(ec);
}

////////////////////////////////////////////////////////////////////////////////
// Public Entry Points

static inline uint64_t sh_mix(uint64_t h, uint64_t v)
{
   h ^= v + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
   return h;
}

static uint64_t prehash_vert_shallow(const core_region_t *r, int32_t vid)
{
   if (vid < 0)
      return UINT64_C(0x55aa55aa);
   const core_vert_t *v = &(r->verts.items[vid]);
   uint64_t h = sh_mix(0, ((uint64_t)v->op << 32) | v->width);
   h = sh_mix(h, ((uint64_t)v->is_signed << 24) | ((uint64_t)v->is_two_state << 16)
                 | ((uint64_t)v->subkind << 8) | v->flags);
   h = sh_mix(h, ((uint64_t)v->bit_lo << 32) | v->ins_width);
   h = sh_mix(h, v->nargs);
   if (v->op == CORE_OP_CONST) {
      for (uint32_t w = 0; w < v->const_nwords; w++) {
         h = sh_mix(h, r->const_a.items[v->const_off + w]);
         h = sh_mix(h, r->const_b.items[v->const_off + w]);
      }
   }
   return h;
}

static uint64_t prehash_vert_d2(const core_region_t *r, int32_t vid)
{
   if (vid < 0)
      return UINT64_C(0x55aa55aa);
   const core_vert_t *v = &(r->verts.items[vid]);
   uint64_t h = prehash_vert_shallow(r, vid);
   if (v->op == CORE_OP_MEM_RD) {
      if (v->a >= 0) {
         const core_net_t *mem = &(r->nets.items[v->a]);
         h = sh_mix(h, ((uint64_t)mem->mem_depth << 32) | mem->width);
         h = sh_mix(h, mem->is_two_state ? 1u : 0u);
      }
      h = sh_mix(h, prehash_vert_shallow(r, v->b));
      h = sh_mix(h, prehash_vert_shallow(r, v->c));
      h = sh_mix(h, v->flags & (CORE_VERT_GUARDED_MEM_RD | CORE_VERT_GUARD_INV));
   }
   else if (v->op != CORE_OP_NET_RD && v->op != CORE_OP_CONST) {
      h = sh_mix(h, prehash_vert_shallow(r, v->a));
      h = sh_mix(h, prehash_vert_shallow(r, v->b));
      h = sh_mix(h, prehash_vert_shallow(r, v->c));
   }
   return h;
}

static uint64_t prehash_comb(const core_region_t *r, const core_sched_t *s,
                             const core_comb_part_t *cp)
{
   uint64_t h = sh_mix(UINT64_C(0x1111), cp->is_scc ? 1u : 0u);
   h = sh_mix(h, cp->verts.count);
   h = sh_mix(h, cp->out_nets.count);
   h = sh_mix(h, cp->n_chg_groups);
   for (unsigned i = 0; i < cp->verts.count; i++)
      h = sh_mix(h, prehash_vert_shallow(r, cp->verts.items[i]));
   for (unsigned i = 0; i < cp->out_nets.count; i++) {
      const int32_t nid = cp->out_nets.items[i];
      const core_net_t *net = &(r->nets.items[nid]);
      h = sh_mix(h, ((uint64_t)net->width << 1) | (net->is_two_state ? 1u : 0u));
      if (cp->n_chg_groups > 0 && s->net_slot[nid] != CORE_NO_SLOT)
         h = sh_mix(h, s->slot_chg_grp[s->net_slot[nid]]);
   }
   return h;
}

static uint64_t prehash_latch(const core_region_t *r, const core_latch_step_t *ls)
{
   uint64_t h = sh_mix(UINT64_C(0x2222), ls->latch_ids.count);
   for (unsigned i = 0; i < ls->latch_ids.count; i++) {
      const core_latch_t *lt = &(r->latches.items[ls->latch_ids.items[i]]);
      const core_net_t *net = &(r->nets.items[lt->net_id]);
      h = sh_mix(h, ((uint64_t)net->width << 1) | (net->is_two_state ? 1u : 0u));
      h = sh_mix(h, prehash_vert_d2(r, lt->en_v));
      h = sh_mix(h, prehash_vert_d2(r, lt->d_v));
   }
   return h;
}

static uint64_t prehash_ff(const core_region_t *r, const core_ff_bank_t *bk)
{
   uint64_t h = sh_mix(UINT64_C(0x3333), ((uint64_t)bk->ff_ids.count << 32) | bk->nwords);
   for (unsigned i = 0; i < bk->ff_ids.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[bk->ff_ids.items[i]]);
      const core_net_t *net = &(r->nets.items[ff->net_id]);
      h = sh_mix(h, ((uint64_t)net->width << 8)
                    | ((uint64_t)(net->is_two_state ? 1u : 0u) << 4)
                    | ((uint64_t)(ff->rst_net >= 0 ? 1u : 0u) << 3)
                    | ((uint64_t)(ff->rst_in_d ? 1u : 0u) << 2)
                    | (uint64_t)(ff->rst_edge & 3u));
      h = sh_mix(h, prehash_vert_d2(r, ff->d_v));
      h = sh_mix(h, prehash_vert_d2(r, ff->en_v));
      h = sh_mix(h, prehash_vert_d2(r, ff->rst_val_v));
   }
   return h;
}

static uint64_t prehash_mw(const core_region_t *r, const core_memwr_bank_t *mb)
{
   uint64_t h = sh_mix(UINT64_C(0x4444), mb->memwr_ids.count);
   for (unsigned i = 0; i < mb->memwr_ids.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[mb->memwr_ids.items[i]]);
      const core_net_t *dm = &(r->nets.items[mw->mem_id]);
      h = sh_mix(h, ((uint64_t)mw->bit_lo << 32) | mw->bit_width);
      h = sh_mix(h, ((uint64_t)dm->mem_depth << 32) | dm->width);
      h = sh_mix(h, dm->is_two_state ? 1u : 0u);
      h = sh_mix(h, prehash_vert_d2(r, mw->en_v));
      h = sh_mix(h, prehash_vert_d2(r, mw->addr_v));
      h = sh_mix(h, prehash_vert_d2(r, mw->data_v));
   }
   return h;
}

static uint64_t prehash_arst(const core_region_t *r, const core_arst_bank_t *ab)
{
   uint64_t h = sh_mix(UINT64_C(0x5555), ((uint64_t)ab->ff_ids.count << 1)
                                         | (ab->is_xedge ? 1u : 0u));
   for (unsigned i = 0; i < ab->ff_ids.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[ab->ff_ids.items[i]]);
      const core_net_t *net = &(r->nets.items[ff->net_id]);
      h = sh_mix(h, ((uint64_t)net->width << 4)
                    | ((uint64_t)(net->is_two_state ? 1u : 0u) << 1)
                    | (ff->rst_in_d ? 1u : 0u));
      h = sh_mix(h, prehash_vert_d2(r, ff->rst_val_v));
      h = sh_mix(h, prehash_vert_d2(r, ff->xedge_d_v));
   }
   return h;
}

typedef struct {
   uint64_t *keys;
   uint32_t *counts;
   uint32_t  cap;
   uint32_t  used;
} prehash_tbl_t;

static void prehash_add(prehash_tbl_t *t, uint8_t kind, uint64_t h)
{
   if (t->used * 2u >= t->cap) {
      const uint32_t ncap = MAX(256u, t->cap * 2u);
      uint64_t *nk = xcalloc_array(ncap, sizeof(uint64_t));
      uint32_t *nc = xcalloc_array(ncap, sizeof(uint32_t));
      for (uint32_t i = 0; i < t->cap; i++) {
         if (t->counts[i] == 0)
            continue;
         uint32_t pos = (uint32_t)(t->keys[i] ^ (t->keys[i] >> 32)) & (ncap - 1u);
         while (nc[pos] != 0)
            pos = (pos + 1u) & (ncap - 1u);
         nk[pos] = t->keys[i];
         nc[pos] = t->counts[i];
      }
      free(t->keys);
      free(t->counts);
      t->keys = nk;
      t->counts = nc;
      t->cap = ncap;
   }
   const uint64_t key = (((uint64_t)kind + 1u) << 60) ^ (h & ((UINT64_C(1) << 60) - 1u));
   uint32_t pos = (uint32_t)(key ^ (key >> 32)) & (t->cap - 1u);
   while (t->counts[pos] != 0) {
      if (t->keys[pos] == key) {
         t->counts[pos]++;
         return;
      }
      pos = (pos + 1u) & (t->cap - 1u);
   }
   t->keys[pos] = key;
   t->counts[pos] = 1u;
   t->used++;
}

static uint32_t prehash_get(const prehash_tbl_t *t, uint8_t kind, uint64_t h)
{
   if (t == NULL || t->cap == 0)
      return 0;
   const uint64_t key = (((uint64_t)kind + 1u) << 60) ^ (h & ((UINT64_C(1) << 60) - 1u));
   uint32_t pos = (uint32_t)(key ^ (key >> 32)) & (t->cap - 1u);
   while (t->counts[pos] != 0) {
      if (t->keys[pos] == key)
         return t->counts[pos];
      pos = (pos + 1u) & (t->cap - 1u);
   }
   return 0;
}

// Emit a unit and, when the census is on, emit it again with numbered
// state accesses (the descriptor fields the emitter fills in are restored)
#define CENSUS_PASS(call, item) do {                            \
      call;                                                     \
      if (ec.census) {                                          \
         __typeof__(item) save_ = (item);                       \
         const bool save_smap_ = ec.use_smap;                   \
         ec.use_smap = false;                                   \
         ec.norm = true;                                        \
         call;                                                  \
         ec.norm = false;                                       \
         ec.use_smap = save_smap_;                              \
         (item) = save_;                                        \
      }                                                         \
   } while (0)

static void svcore_emit_region_ex(core_region_t *r, mir_context_t *mc,
                                  const prehash_tbl_t *ptbl,
                                  shape_dedup_t *dedup,
                                  uint32_t *shared_out,
                                  uint32_t *emitted_out)
{
   assert(r != NULL && mc != NULL);
   core_sched_t *s = r->sched;
   if (s == NULL || s->failed)
      return;

   const uint64_t t0 = get_timestamp_us();

   const char *wdenv = getenv("NVC_SVCORE_WAVE_DIRTY");
   const bool wdirty_env = (wdenv == NULL || *wdenv == '\0' || atoi(wdenv) != 0);
   const bool wdirty = wdirty_env
      && (access_has_wave_specs() || access_has_implied_full())
      && (r->mat_nets.count > 0);
   s->wave_dirty = wdirty;

   uint8_t *slot_is_pub = NULL;
   if (wdirty) {
      slot_is_pub = xcalloc_array(MAX(1u, s->n_state_words), 1);
      for (unsigned i = 0; i < r->outputs.count; i++) {
         const int32_t nid = core_net_find(r, r->outputs.items[i]);
         const uint32_t sl = s->net_slot[nid];
         if (sl == CORE_NO_SLOT)
            continue;
         const uint32_t nw = core_nwords(r->nets.items[nid].width);
         for (uint32_t w = 0; w < nw && sl + w < s->n_state_words; w++)
            slot_is_pub[sl + w] = 1;
      }
      for (unsigned i = 0; i < r->mat_nets.count; i++) {
         const core_mat_t *m = &(r->mat_nets.items[i]);
         if (m->is_mem)
            continue;
         if (m->is_scalarised) {
            for (uint32_t e = 0; e < m->nelems; e++) {
               const int32_t enid = core_net_find(r, m->raw_nid + (int32_t)e);
               const uint32_t sl = s->net_slot[enid];
               if (sl == CORE_NO_SLOT)
                  continue;
               const uint32_t nw = core_nwords(r->nets.items[enid].width);
               for (uint32_t w = 0; w < nw && sl + w < s->n_state_words; w++)
                  slot_is_pub[sl + w] = 1;
            }
         }
         else {
            const int32_t nid = core_net_find(r, m->raw_nid);
            const uint32_t sl = s->net_slot[nid];
            if (sl == CORE_NO_SLOT)
               continue;
            const uint32_t nw = core_nwords(r->nets.items[nid].width);
            for (uint32_t w = 0; w < nw && sl + w < s->n_state_words; w++)
               slot_is_pub[sl + w] = 1;
         }
      }
   }

   const char *cenv = getenv("NVC_SV_CORE_CENSUS");
   emit_ctx_t ec = {
      .census      = cenv != NULL && *cenv != '\0' && atoi(cenv) > 0,
      .wave_dirty  = wdirty,
      .slot_is_pub = slot_is_pub,
      .r           = r,
      .s           = s,
      .mc          = mc,
      .dedup       = dedup,
      .vcache      = xcalloc_array(MAX(1u, r->verts.count), sizeof(eval_t)),
      .vgen        = xcalloc_array(MAX(1u, r->verts.count), sizeof(uint32_t)),
      .ncache      = xcalloc_array(MAX(1u, r->nets.count), sizeof(eval_t)),
      .ngen        = xcalloc_array(MAX(1u, r->nets.count), sizeof(uint32_t)),
   };

   const unsigned njobs =
      2u * (s->comb_parts.count + s->latch_steps.count
            + s->ff_banks.count + s->mw_banks.count)
      + s->arst_banks.count;
   commit_pool_t cpool;
   commit_pool_start(&cpool, &ec, MAX(njobs * 2u, 2u));
   ec.units_remaining = njobs;

   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      ec.use_smap = (dedup != NULL
                     && prehash_get(ptbl, SHAPE_COMB,
                                    prehash_comb(r, s, &(s->comb_parts.items[p]))) >= 2u);
      CENSUS_PASS(emit_comb_partition(&ec, &(s->comb_parts.items[p]), false),
                  s->comb_parts.items[p]);
      CENSUS_PASS(emit_comb_partition(&ec, &(s->comb_parts.items[p]), true),
                  s->comb_parts.items[p]);
   }

   for (unsigned l = 0; l < s->latch_steps.count; l++) {
      ec.use_smap = (dedup != NULL
                     && prehash_get(ptbl, SHAPE_LATCH,
                                    prehash_latch(r, &(s->latch_steps.items[l]))) >= 2u);
      CENSUS_PASS(emit_latch_step(&ec, &(s->latch_steps.items[l]), false),
                  s->latch_steps.items[l]);
      CENSUS_PASS(emit_latch_step(&ec, &(s->latch_steps.items[l]), true),
                  s->latch_steps.items[l]);
   }

   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      ec.use_smap = (dedup != NULL
                     && prehash_get(ptbl, SHAPE_FF,
                                    prehash_ff(r, &(s->ff_banks.items[b]))) >= 2u);
      CENSUS_PASS(emit_ff_bank(&ec, &(s->ff_banks.items[b]), false),
                  s->ff_banks.items[b]);
      CENSUS_PASS(emit_ff_bank(&ec, &(s->ff_banks.items[b]), true),
                  s->ff_banks.items[b]);
   }

   for (unsigned m = 0; m < s->mw_banks.count; m++) {
      ec.use_smap = (dedup != NULL
                     && prehash_get(ptbl, SHAPE_MW,
                                    prehash_mw(r, &(s->mw_banks.items[m]))) >= 2u);
      CENSUS_PASS(emit_memwr_bank(&ec, &(s->mw_banks.items[m]), false),
                  s->mw_banks.items[m]);
      CENSUS_PASS(emit_memwr_bank(&ec, &(s->mw_banks.items[m]), true),
                  s->mw_banks.items[m]);
   }

   for (unsigned a = 0; a < s->arst_banks.count; a++) {
      ec.use_smap = (dedup != NULL
                     && prehash_get(ptbl, SHAPE_ARST,
                                    prehash_arst(r, &(s->arst_banks.items[a]))) >= 2u);
      CENSUS_PASS(emit_arst_bank(&ec, &(s->arst_banks.items[a])),
                  s->arst_banks.items[a]);
   }

   free(ec.vcache);
   free(ec.vgen);
   free(ec.ncache);
   free(ec.ngen);
   ec.vcache = NULL; ec.vgen = NULL; ec.ncache = NULL; ec.ngen = NULL;

   commit_pool_finish(&cpool, &ec);

   if (shared_out != NULL)  *shared_out  += ec.shared_units;
   if (emitted_out != NULL) *emitted_out += ec.emitted_units;

   ACLEAR(ec.smap_vals);
   ACLEAR(ec.smap_off_val);
   ACLEAR(ec.smap_off_bb);
   ACLEAR(ec.smap_off_dom);
   free(ec.rank_key);
   free(ec.rank_val);
   free(ec.slot_is_pub);

   s->emit_us = get_timestamp_us() - t0;
}

void svcore_emit_region(core_region_t *r, mir_context_t *mc)
{
   svcore_emit_region_ex(r, mc, NULL, NULL, NULL, NULL);
}

static void check_unit_jit_irs(jit_t *jit, mir_context_t *mc, ident_t sym,
                               bool is_4s, uint32_t *max_2s, uint32_t *max_4s,
                               uint32_t *n_huge, uint64_t *tot_irs)
{
   if (sym == NULL)
      return;
   jit_handle_t h = jit_compile(jit, sym);
   jit_func_t *f = jit_get_func(jit, h);
   if (f->nirs == 0) {
      mir_unit_t *mu = mir_get_unit(mc, sym);
      assert(mu != NULL);
      jit_irgen(f, mu);
   }
   *tot_irs += f->nirs;
   if (is_4s) {
      if (f->nirs > *max_4s) *max_4s = f->nirs;
   }
   else {
      if (f->nirs > *max_2s) *max_2s = f->nirs;
   }
   if (f->nirs > 32768) {
      (*n_huge)++;
      printf("  SVCORE-JIT-WARN: %s has nirs=%u (> 32768)\n",
             istr(sym), f->nirs);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Ahead-of-time compilation

typedef struct {
   ident_t  sym;
   uint32_t nodes;
} precompile_unit_t;

static int precompile_cmp(const void *a, const void *b)
{
   const precompile_unit_t *ua = a, *ub = b;
   return ua->nodes < ub->nodes ? 1 : ua->nodes > ub->nodes ? -1 : 0;
}

// 0: lazy compile at run time, 1: compile the units that were hot in an
// earlier run ahead of the run, 2: compile every unit
static int precompile_mode(void)
{
   // An explicit --sv-engine=core waits for the compile of what it knew was
   // hot, so that the run starts warm; NVC_SV_CORE_PRECOMPILE=0|1|all
   // overrides in either direction
   const char *env = getenv("NVC_SV_CORE_PRECOMPILE");
   if (env != NULL && *env != '\0')
      return strcmp(env, "all") == 0 ? 2 : atoi(env) != 0 ? 1 : 0;
   const int eng = opt_get_int(OPT_SV_ENGINE);
   return (eng == SV_ENGINE_CORE || eng == SV_ENGINE_AUTO) ? 1 : 0;
}

typedef A(ident_t) precompile_list_t;

static precompile_list_t pending_precompile = AINIT;
static int               pending_precompile_mode = 0;

void svcore_clear_pending_precompile(void)
{
   ACLEAR(pending_precompile);
   pending_precompile_mode = 0;
}

static void svcore_collect_precompile_units(core_design_t *d,
                                            precompile_list_t *out,
                                            int mode)
{
   A(precompile_unit_t) units_2s = AINIT;
   A(precompile_unit_t) units_4s = AINIT;
   hset_t *seen_syms = hset_new(64);
   for (unsigned i = 0; i < d->regions.count; i++) {
      const core_region_t *r = d->regions.items[i];
      const core_sched_t *s = r->sched;
      if (r->opaques.count > 0 || s == NULL || s->failed)
         continue;
      const bool pre_4s = (mode == 2 && !r->two_state_mode);
#define ADD(list, field) \
      for (unsigned k = 0; k < s->list.count; k++) { \
         const typeof(s->list.items[0]) *u = &(s->list.items[k]); \
         if (u->sym_2s != NULL && !hset_contains(seen_syms, u->sym_2s)) { \
            hset_insert(seen_syms, u->sym_2s); \
            APUSH(units_2s, ((precompile_unit_t){ u->sym_2s, u->mir_nodes_2s })); \
         } \
         if (pre_4s && u->sym_4s != NULL && !hset_contains(seen_syms, u->sym_4s)) { \
            hset_insert(seen_syms, u->sym_4s); \
            APUSH(units_4s, ((precompile_unit_t){ u->sym_4s, u->mir_nodes_4s })); \
         } \
      }
      ADD(comb_parts, comb);
      ADD(latch_steps, latch);
      ADD(ff_banks, ff);
      ADD(mw_banks, mw);
#undef ADD
      if (!pre_4s) {
         for (unsigned ai = 0; ai < s->arst_domains.count; ai++) {
            const core_arst_domain_t *ad = &(s->arst_domains.items[ai]);
            for (unsigned k = 0; k < ad->mw_bank_ids.count; k++) {
               const uint32_t mb_i = ad->mw_bank_ids.items[k];
               if (mb_i < s->mw_banks.count) {
                  const core_memwr_bank_t *mb = &(s->mw_banks.items[mb_i]);
                  if (mb->sym_4s != NULL && !hset_contains(seen_syms, mb->sym_4s)) {
                     hset_insert(seen_syms, mb->sym_4s);
                     APUSH(units_4s, ((precompile_unit_t){ mb->sym_4s, mb->mir_nodes_4s }));
                  }
               }
            }
         }
      }
      for (unsigned k = 0; k < s->arst_banks.count; k++) {
         const core_arst_bank_t *a = &(s->arst_banks.items[k]);
         if (a->sym_4s != NULL && !hset_contains(seen_syms, a->sym_4s)) {
            hset_insert(seen_syms, a->sym_4s);
            APUSH(units_4s, ((precompile_unit_t){ a->sym_4s, a->mir_nodes_4s }));
         }
      }
   }
   hset_free(seen_syms);

   // Pack all _2s units contiguously before any _4s units so hot _2s code
   // stays together in earlier JIT slabs without interleaved _4s bodies.
   if (units_2s.count > 0) {
      qsort(units_2s.items, units_2s.count, sizeof(precompile_unit_t),
            precompile_cmp);
      for (unsigned i = 0; i < units_2s.count; i++)
         APUSH(*out, units_2s.items[i].sym);
   }
   if (units_4s.count > 0) {
      qsort(units_4s.items, units_4s.count, sizeof(precompile_unit_t),
            precompile_cmp);
      for (unsigned i = 0; i < units_4s.count; i++)
         APUSH(*out, units_4s.items[i].sym);
   }
   ACLEAR(units_2s);
   ACLEAR(units_4s);
}

static unsigned svcore_precompile_list(const ident_t *names, unsigned count,
                                       int mode, mir_context_t *mc,
                                       uint64_t *elapsed_us_out)
{
   if (count == 0 || mc == NULL || !opt_get_int(OPT_JIT_CACHE) || mode == 0)
      return 0;

   const uint64_t t0 = get_timestamp_us();
   unsigned nworkers = MIN(8u, MAX(1u, thread_max_workers()));
   const char *env = getenv("NVC_JIT_WORKERS");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      nworkers = (unsigned)atoi(env);

   jit_t *jit = jit_new(NULL, mc);
   jit_register_llvm_plugin(jit);
   unsigned hits = 0;
   const unsigned queued =
      jit_precompile(jit, names, count, nworkers, mode == 1, &hits);
   jit_free(jit);

   const uint64_t elapsed_us = get_timestamp_us() - t0;
   if (elapsed_us_out != NULL)
      *elapsed_us_out = elapsed_us;

   if (core_stats_enabled()) {
      printf("SVCORE-PRECOMPILE: %u units, %u queued, %u cache hits, "
             "%u threads, %.1fms\n", count, queued, hits, nworkers,
             (double)elapsed_us / 1000.0);
      fflush(stdout);
   }
   return queued;
}

void svcore_queue_precompile_design(core_design_t *d)
{
   svcore_clear_pending_precompile();
   const int mode = precompile_mode();
   if (d == NULL || !opt_get_int(OPT_JIT_CACHE) || mode == 0)
      return;

   svcore_collect_precompile_units(d, &pending_precompile, mode);
   pending_precompile_mode = mode;
}

bool svcore_has_pending_precompile(void)
{
   return pending_precompile.count > 0 && pending_precompile_mode != 0;
}

void svcore_run_deferred_precompile(mir_context_t *mc)
{
   if (pending_precompile.count == 0 || pending_precompile_mode == 0) {
      svcore_clear_pending_precompile();
      return;
   }

   (void)svcore_precompile_list(pending_precompile.items,
                                pending_precompile.count,
                                pending_precompile_mode, mc, NULL);
   svcore_clear_pending_precompile();
}

void svcore_precompile_design(core_design_t *d, mir_context_t *mc)
{
   const int mode = precompile_mode();
   if (d == NULL || mc == NULL || !opt_get_int(OPT_JIT_CACHE) || mode == 0)
      return;

   precompile_list_t names = AINIT;
   svcore_collect_precompile_units(d, &names, mode);
   if (names.count > 0) {
      uint64_t us = 0;
      const unsigned queued =
         svcore_precompile_list(names.items, names.count, mode, mc, &us);
      d->precompile_us = us;
      d->precompile_units = queued;
   }
   ACLEAR(names);
}

void svcore_emit_design(core_design_t *d, mir_context_t *mc)
{
   if (d == NULL || mc == NULL)
      return;

   const uint64_t t0 = get_timestamp_us();
   uint32_t n_units = 0, max_2s = 0, max_4s = 0;
   uint64_t tot_nodes = 0;

   const char *senv = getenv("NVC_SV_CORE_SHARE");
   const bool share_en = (senv == NULL || *senv == '\0' || atoi(senv) != 0);
   prehash_tbl_t ptbl = { 0 };
   shape_dedup_t dedup = { 0 };
   if (share_en) {
      for (unsigned i = 0; i < d->regions.count; i++) {
         const core_region_t *r = d->regions.items[i];
         const core_sched_t *s = r->sched;
         if (r->opaques.count > 0 || s == NULL || s->failed)
            continue;
         for (unsigned p = 0; p < s->comb_parts.count; p++)
            prehash_add(&ptbl, SHAPE_COMB, prehash_comb(r, s, &(s->comb_parts.items[p])));
         for (unsigned l = 0; l < s->latch_steps.count; l++)
            prehash_add(&ptbl, SHAPE_LATCH, prehash_latch(r, &(s->latch_steps.items[l])));
         for (unsigned b = 0; b < s->ff_banks.count; b++)
            prehash_add(&ptbl, SHAPE_FF, prehash_ff(r, &(s->ff_banks.items[b])));
         for (unsigned m = 0; m < s->mw_banks.count; m++)
            prehash_add(&ptbl, SHAPE_MW, prehash_mw(r, &(s->mw_banks.items[m])));
         for (unsigned a = 0; a < s->arst_banks.count; a++)
            prehash_add(&ptbl, SHAPE_ARST, prehash_arst(r, &(s->arst_banks.items[a])));
      }
   }

   d->shared_units = 0;
   d->emitted_units = 0;

   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      if (r->opaques.count > 0 || r->sched == NULL || r->sched->failed)
         continue;
      svcore_emit_region_ex(r, mc, share_en ? &ptbl : NULL,
                            share_en ? &dedup : NULL,
                            &(d->shared_units), &(d->emitted_units));

      const core_sched_t *s = r->sched;
      for (unsigned p = 0; p < s->comb_parts.count; p++) {
         const core_comb_part_t *cp = &(s->comb_parts.items[p]);
         n_units += 2;
         tot_nodes += cp->mir_nodes_2s + cp->mir_nodes_4s;
         if (cp->mir_nodes_2s > max_2s) max_2s = cp->mir_nodes_2s;
         if (cp->mir_nodes_4s > max_4s) max_4s = cp->mir_nodes_4s;
      }
      for (unsigned l = 0; l < s->latch_steps.count; l++) {
         const core_latch_step_t *ls = &(s->latch_steps.items[l]);
         n_units += 2;
         tot_nodes += ls->mir_nodes_2s + ls->mir_nodes_4s;
         if (ls->mir_nodes_2s > max_2s) max_2s = ls->mir_nodes_2s;
         if (ls->mir_nodes_4s > max_4s) max_4s = ls->mir_nodes_4s;
      }
      for (unsigned b = 0; b < s->ff_banks.count; b++) {
         const core_ff_bank_t *bk = &(s->ff_banks.items[b]);
         n_units += 2;
         tot_nodes += bk->mir_nodes_2s + bk->mir_nodes_4s;
         if (bk->mir_nodes_2s > max_2s) max_2s = bk->mir_nodes_2s;
         if (bk->mir_nodes_4s > max_4s) max_4s = bk->mir_nodes_4s;
      }
      for (unsigned m = 0; m < s->mw_banks.count; m++) {
         const core_memwr_bank_t *mb = &(s->mw_banks.items[m]);
         n_units += 2;
         tot_nodes += mb->mir_nodes_2s + mb->mir_nodes_4s;
         if (mb->mir_nodes_2s > max_2s) max_2s = mb->mir_nodes_2s;
         if (mb->mir_nodes_4s > max_4s) max_4s = mb->mir_nodes_4s;
      }
      for (unsigned a = 0; a < s->arst_banks.count; a++) {
         const core_arst_bank_t *ab = &(s->arst_banks.items[a]);
         n_units += 1;
         tot_nodes += ab->mir_nodes_4s;
         if (ab->mir_nodes_4s > max_4s) max_4s = ab->mir_nodes_4s;
      }

      if (r->desc_blob == NULL) {
         r->desc_blob = svcore_build_desc(r, &r->desc_size);
         r->desc_built = true;
      }
      // Keep graph arenas alive under unit_test for test_svcore
      if (!opt_get_int(OPT_UNIT_TEST))
         svcore_release_region_graph(r);
   }

   free(ptbl.keys);
   free(ptbl.counts);
   free(dedup.slots);

   d->emit_us = get_timestamp_us() - t0;

   if (census_exact.count > 0) {
      const char *dump = getenv("NVC_SV_CORE_CENSUS_DUMP");
      FILE *df = dump != NULL && *dump != '\0' ? fopen(dump, "w") : NULL;
      for (unsigned i = 0; df != NULL && i < census_exact.count
              && i < census_norm.count; i++) {
         for (int b = 0; b < 8; b++)
            fprintf(df, "%02x", census_exact.items[i].digest[b]);
         fputc(' ', df);
         for (int b = 0; b < 8; b++)
            fprintf(df, "%02x", census_norm.items[i].digest[b]);
         fprintf(df, " %u\n", census_exact.items[i].nodes);
      }
      if (df != NULL)
         fclose(df);
      d->census_units = census_exact.count;
      d->census_exact = census_report("exact", census_exact.items,
                                      census_exact.count);
      d->census_shape = census_report("shape", census_norm.items,
                                      census_norm.count);
      fflush(stdout);
      ACLEAR(census_exact);
      ACLEAR(census_norm);
   }

   if (core_stats_enabled()) {
      printf("SVCORE-EMIT: %u units (%u emitted, %u shared) in %.1fms: "
             "tot_mir_nodes=%"PRIu64" max_2s_nodes=%u max_4s_nodes=%u\n",
             n_units, d->emitted_units, d->shared_units,
             (double)d->emit_us / 1000.0, tot_nodes, max_2s, max_4s);
      fflush(stdout);
   }

   const char *chk = getenv("NVC_SV_CORE_CHECK_JIT");
   if (chk != NULL && *chk != '\0' && atoi(chk) > 0) {
      const uint64_t jt0 = get_timestamp_us();
      jit_t *jit = jit_new(NULL, mc);
      uint32_t max_2s_irs = 0, max_4s_irs = 0, n_huge = 0;
      uint64_t tot_irs = 0;
      for (unsigned i = 0; i < d->regions.count; i++) {
         const core_region_t *r = d->regions.items[i];
         const core_sched_t *s = r->sched;
         if (r->opaques.count > 0 || s == NULL || s->failed)
            continue;
         for (unsigned p = 0; p < s->comb_parts.count; p++) {
            check_unit_jit_irs(jit, mc, s->comb_parts.items[p].sym_2s, false,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
            check_unit_jit_irs(jit, mc, s->comb_parts.items[p].sym_4s, true,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
         }
         for (unsigned l = 0; l < s->latch_steps.count; l++) {
            check_unit_jit_irs(jit, mc, s->latch_steps.items[l].sym_2s, false,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
            check_unit_jit_irs(jit, mc, s->latch_steps.items[l].sym_4s, true,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
         }
         for (unsigned b = 0; b < s->ff_banks.count; b++) {
            check_unit_jit_irs(jit, mc, s->ff_banks.items[b].sym_2s, false,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
            check_unit_jit_irs(jit, mc, s->ff_banks.items[b].sym_4s, true,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
         }
         for (unsigned m = 0; m < s->mw_banks.count; m++) {
            check_unit_jit_irs(jit, mc, s->mw_banks.items[m].sym_2s, false,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
            check_unit_jit_irs(jit, mc, s->mw_banks.items[m].sym_4s, true,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
         }
         for (unsigned a = 0; a < s->arst_banks.count; a++) {
            check_unit_jit_irs(jit, mc, s->arst_banks.items[a].sym_4s, true,
                               &max_2s_irs, &max_4s_irs, &n_huge, &tot_irs);
         }
      }
      jit_free(jit);
      printf("SVCORE-JIT-CHECK: %u units irgen'd in %.1fms: "
             "tot_irs=%"PRIu64" max_2s_irs=%u max_4s_irs=%u huge_irs(>32768)=%u\n",
             n_units, (double)(get_timestamp_us() - jt0) / 1000.0,
             tot_irs, max_2s_irs, max_4s_irs, n_huge);
      fflush(stdout);
   }
}
